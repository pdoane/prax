// WebAssembly's JavaScript interface in lib/js: the WebAssembly namespace, its classes and its errors.
//
// wasm-js-api-2 - https://webassembly.github.io/spec/js-api/
// wasm-web-api-2 - https://webassembly.github.io/spec/web-api/
// wasm-js-api-2-fork-js-promise-integration - https://webassembly.github.io/js-promise-integration/js-api/

#include "pr/wasm_js.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/js_binding.h"
#include "pr/js_class.h"
#include "pr/mem.h"
#include "pr/mime.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// The agent

// The errors of the namespace (wasm-js-api-2/#error-objects).
enum {
    ErrorKind_Compile,
    ErrorKind_Link,
    ErrorKind_Runtime,
    ErrorKind_Suspend,
    ErrorKind_Count,
};
typedef uint8_t ErrorKind;
constexpr PrStringView kErrorNames[ErrorKind_Count] = {"CompileError", "LinkError", "RuntimeError", "SuspendError"};

// The most elements that a table may have, as the JS API's implementation limits allow.
constexpr double kMaxTableElements = kPrWasmMaxTableElements;

// The detach key of every memory's buffer (wasm-js-api-2/#create-a-fixed-length-memory-buffer), which only the memory's
// growth uses, so that script cannot detach the buffer.
constexpr char kMemoryDetachKey = 0;

// The kind of the opaque objects that stand for a store's GC objects (prJsObjectCreateOpaque).
constexpr char kObjectKind = 0;

// The key of the agent in its heap's data.
constexpr char kAgentKey = 0;

// The builtins of the js-string set (wasm-js-api-2/#builtins-js-string), which kStringBuiltins lists.
constexpr uint32_t kStringBuiltinCount = 13;

// A realm's own objects that the binding reaches from C, which the realm keeps (prJsRealmSetData): the namespace's
// error constructors, and %Error%, which constructs their objects.
struct WasmRealm {
    PrJsValue errorConstructor;
    PrJsValue errors[ErrorKind_Count];
    PrWasmFunction* PR_NULLABLE strings[kStringBuiltinCount]; // the string builtins' functions, once imported
};

constexpr char kRealmKey = 0;

// A host function made from a script function that an instance imports: the function, the realm that imported it, whose
// script the call runs in, the incumbent realm of its creation, which its calls run as a callback of
// (wasm-js-api-2/#create-a-host-function), and whether it is a suspending function, of a Suspending marker. The host
// function's cell owns it, and traces the function and the realms (EntityCell).
struct HostImport {
    PrJsValue function;
    PrJsRealm* realm;
    PrJsRealm* incumbent;
    const PrWasmFuncType* type;
    PrWasmFunction* host;
    bool suspending;
};

// An exported function's object (wasm-js-api-2/#exported-function), which its native function's context is: what a call
// reads of the function, so that a call asks nothing of its store or its type.
struct ExportedFunction {
    PrWasmFunction* function;
    PrWasmStore* store;
    const PrWasmFuncType* type;
    uint32_t params;
    uint32_t results;
    bool hidden;                // a parameter or a result has no value in script (hiddenFromScript)
    PrJsValue object;           // which the function's entity's cell keeps, and which keeps the cell (EntityCell)
};

struct WasmAgent;

// A promising function's call that waits on a promise: its suspension, which it owns until the call resumes, the
// exported function that the call made, and the suspending import that it waits in, whose results the promise gives.
// Its wrapper, which only the promise's reactions hold, keeps the promising function's promise.
struct SuspendedCall {
    PrWasmSuspension* PR_NULLABLE suspension;
    const ExportedFunction* exported;
    const HostImport* host;
    WasmAgent* PR_NULLABLE agent;   // null once the agent went, which abandoned the suspension
    uint32_t index;                 // its place in its agent's list
};

// What the realms of one heap share, which the heap keeps (prJsHeapSetData): the store, whose entities and GC objects
// are cells of the heap, which the collector frees once neither script nor the store reaches them. The heap traces the
// store through the agent (prWasmStoreTrace).
//
// An entity's cell (EntityCell) keeps the script objects that stand for it, as their caches ask: its wrapper, the
// exported functions' objects of its functions (wasm-js-api-2/#exported-function-cache), and a memory's buffer until
// the memory grows. Each of them keeps the cell in turn, so that they live and die together. A GC object's opaque
// object, once script meets it, is in the object's slot, so that the two live together (the exported GC object cache,
// wasm-js-api-2/#exported-gc-object-cache). A host value that a reference holds is the value's bits, or a number's
// cell, so it needs no cache (wasm-js-api-2/#host-value-cache).
struct WasmAgent {
    PrJsHeap* heap;
    PrWasmStore* store;
    const PrWasmFuncType* jsTagType;              // JSTag's type, (externref) -> ()
    PrWasmTag* PR_NULLABLE jsTag;                 // WebAssembly.JSTag's tag, once a realm binds the namespace
    PrJsRoot* PR_NULLABLE awaited;                // the promise that a suspending import suspended its call on
    const HostImport* PR_NULLABLE awaiting;       // the import, whose results the promise gives
    RawArray<SuspendedCall*> suspended;           // the calls that wait on promises, whose suspensions the agent
                                                  // abandons before its store goes, as the heap's data goes first

    // Each string builtin's type, once an import needs it.
    const PrWasmFuncType* PR_NULLABLE stringTypes[kStringBuiltinCount];
};

// ---------------------------------------------------------------------------------------------------------------------
// GC objects and host values in the heap

// The host word of a reference to a number's cell, which no value's bits reach: the cell's address with this bit set.
// Any other host word is a value's bits.
constexpr uint64_t kBoxWord = uint64_t(1) << 61;

// A number that a host value reference holds, which no i31 holds.
struct NumberBox {
    PrJsValue value;
};

void traceRef(void* PR_NULLABLE context, PrWasmRef ref) {
    PrJsTracer* tracer = static_cast<PrJsTracer*>(context);
    if (PrWasmObject* object = prWasmRefObject(ref)) {
        prJsTracerVisitCell(tracer, object);
        return;
    }
    uint64_t word = prWasmRefHost(ref);
    if ((word & kBoxWord) != 0)
        prJsTracerVisitCell(tracer, reinterpret_cast<void*>(uintptr_t(word & ~kBoxWord)));
    else
        prJsTracerVisit(tracer, PrJsValue{word});
}

// An entity's cell reaches the entity, which a reference of the store reaches.
void traceEntityRef(void* PR_NULLABLE context, PrWasmEntity* entity) {
    prJsTracerVisitCell(static_cast<PrJsTracer*>(context), prWasmEntitySlot(entity));
}

// The visitor of the store's references, which reports them to the heap's tracer.
PrWasmVisitor visitorOf(PrJsTracer* tracer) {
    return {.ref = traceRef, .entity = traceEntityRef, .context = tracer};
}

// A GC object's cell reaches its opaque object and what its fields hold.
void traceObject(void* cell, PrJsTracer* tracer) {
    PrWasmObject* object = static_cast<PrWasmObject*>(cell);
    if (void* opaque = prWasmObjectSlot(object))
        prJsTracerVisit(tracer, prJsObjectValue(static_cast<PrJsObject*>(opaque)));
    PrWasmVisitor visitor = visitorOf(tracer);
    prWasmObjectTrace(object, &visitor);
}

void traceBox(void*, PrJsTracer*) {}

constexpr PrJsCellClass kObjectCellClass = {.traceFn = traceObject};
constexpr PrJsCellClass kBoxCellClass = {.traceFn = traceBox};

// The cell of an entity of the store (prWasmEntitySlot): the script objects that stand for it, which it keeps for their
// caches' sake, and what the binding keeps for it, which it frees with the entity. A function of the host is an
// import's (`host`) or a string builtin's of `realm`.
struct EntityCell {
    PrWasmEntity* entity;
    PrJsValue wrapper;                           // its Instance, Memory, Table, Global or Tag, once script meets it
    PrJsValue opaque;                            // the object that stands for the cell, which its functions and its
                                                 // buffer hold, once one does
    PrJsValue buffer;                            // a memory's buffer, until the memory grows
    RawArray<struct ExportedFunction*> exported; // the records of its functions' objects
    HostImport* PR_NULLABLE host;
    PrJsRealm* PR_NULLABLE realm;
    PrJsHeap* heap;
    uint64_t accounted;                         // the entity's bytes, which the heap counts (prJsHeapAdjustExternal)
};

constexpr char kEntityOpaqueKind = 0;

EntityCell* PR_NULLABLE cellOf(PrWasmEntity* PR_NULLABLE entity) {
    return entity != nullptr ? static_cast<EntityCell*>(prWasmEntitySlot(entity)) : nullptr;
}

void traceEntityCell(void* bytes, PrJsTracer* tracer) {
    const EntityCell* cell = static_cast<const EntityCell*>(bytes);
    prJsTracerVisit(tracer, cell->wrapper);
    prJsTracerVisit(tracer, cell->opaque);
    prJsTracerVisit(tracer, cell->buffer);
    for (uint32_t i = 0; i < cell->exported.count; ++i)
        prJsTracerVisit(tracer, cell->exported.data[i]->object);
    if (cell->host != nullptr) {
        prJsTracerVisit(tracer, cell->host->function);
        prJsTracerVisitRealm(tracer, cell->host->realm);
        prJsTracerVisitRealm(tracer, cell->host->incumbent);
    }
    if (cell->realm != nullptr)
        prJsTracerVisitRealm(tracer, cell->realm);
    PrWasmVisitor visitor = visitorOf(tracer);
    prWasmEntityTrace(cell->entity, &visitor);
}

void finalizeEntityCell(void* bytes) {
    EntityCell* cell = static_cast<EntityCell*>(bytes);
    for (uint32_t i = 0; i < cell->exported.count; ++i)
        prMemoryFree(cell->exported.data[i]);
    cell->exported.reset();
    prMemoryFree(cell->host);
    prJsHeapAdjustExternal(cell->heap, -int64_t(cell->accounted));
    prWasmEntityFinalize(cell->entity);
}

// Tells the heap of the bytes that the entity keeps, a memory's or a table's, as many as it has now, so that entities
// that die are collected as often as their bytes ask.
void accountEntity(EntityCell* cell) {
    uint64_t size = prWasmEntityBytes(cell->entity);
    prJsHeapAdjustExternal(cell->heap, int64_t(size) - int64_t(cell->accounted));
    cell->accounted = size;
}

constexpr PrJsCellClass kEntityCellClass = {.traceFn = traceEntityCell, .finalizeFn = finalizeEntityCell};

// The object that stands for an entity's cell, which an object that needs the entity holds, made once.
PrJsValue opaqueOf(PrJsRealm* realm, EntityCell* cell) {
    if (prJsValueIsUndefined(cell->opaque)) {
        cell->opaque = prJsObjectValue(prJsObjectCreateOpaque(realm, &kEntityOpaqueKind, cell));
        prJsCellWritten(cell);
    }
    return cell->opaque;
}

// The store's heap functions (PrWasmStoreOptions): a GC object is a cell, allocated at a safepoint of the heap.
void* PR_NULLABLE allocateObject(void* PR_NULLABLE context, size_t size) {
    PrJsHeap* heap = static_cast<WasmAgent*>(context)->heap;
    prJsHeapSafepoint(heap);
    return prJsCellCreate(heap, &kObjectCellClass, size);
}

void objectWritten(void* PR_NULLABLE, PrWasmObject* object) {
    prJsCellWritten(object);
}

// An entity that the store creates is a cell of the heap, which the current scope keeps until the store reaches it. The
// collection that the safepoint may run comes after the cell, whose trace reaches what the entity holds from the start,
// as a table's initial elements.
void entityCreated(void* PR_NULLABLE context, PrWasmEntity* entity) {
    PrJsHeap* heap = static_cast<WasmAgent*>(context)->heap;
    EntityCell* cell = static_cast<EntityCell*>(prJsCellCreate(heap, &kEntityCellClass, sizeof(EntityCell)));
    cell->entity = entity;
    cell->heap = heap;
    prWasmEntitySetSlot(entity, cell);
    prJsScopeKeepCell(heap, cell);
    accountEntity(cell);
    prJsHeapSafepoint(heap);
}

void entityWritten(void* PR_NULLABLE, PrWasmEntity* entity) {
    if (EntityCell* cell = cellOf(entity))
        prJsCellWritten(cell);
}

void traceAgent(void* data, PrJsTracer* tracer) {
    WasmAgent* agent = static_cast<WasmAgent*>(data);
    PrWasmVisitor visitor = visitorOf(tracer);
    prWasmStoreTrace(agent->store, &visitor);
    if (agent->jsTag != nullptr)
        prJsTracerVisitCell(tracer, cellOf(prWasmTagEntity(agent->jsTag)));
}

// A memory or a table grew. wasm-js-api-2/#refresh-the-memory-buffer: the buffer of a memory that grew is detached, and
// the next read of `buffer` makes a new one over the memory's bytes, which may have moved.
void entityGrown(void* PR_NULLABLE, PrWasmEntity* entity) {
    EntityCell* cell = cellOf(entity);
    if (cell == nullptr)
        return;
    accountEntity(cell);
    if (prJsValueIsUndefined(cell->buffer))
        return;
    prJsArrayBufferDetach(cell->buffer, &kMemoryDetachKey);
    cell->buffer = prJsUndefined();
}

// The store goes first, and its entities' cells free them as the heap frees its cells.
void destroyAgent(void* data) {
    WasmAgent* agent = static_cast<WasmAgent*>(data);
    if (agent->awaited != nullptr)
        prJsRootDestroy(agent->awaited);
    // The calls that still wait let go of their suspensions with the store; their wrappers are finalized after.
    for (SuspendedCall* suspended : agent->suspended) {
        if (suspended->suspension != nullptr)
            prWasmSuspensionAbandon(agent->store, suspended->suspension);
        suspended->suspension = nullptr;
        suspended->agent = nullptr;
    }
    agent->suspended.reset();
    prWasmStoreDestroy(agent->store);
    prMemoryFree(agent);
}

// A memory that has no address space left collects the heap, whose memories that nothing reaches then free theirs.
void reclaim(void* PR_NULLABLE context) {
    prJsHeapCollect(static_cast<WasmAgent*>(context)->heap);
}

// The store's calls stop as the heap's script does, when its interrupt function says to.
bool askInterrupt(void* PR_NULLABLE context) {
    return prJsHeapAskInterrupt(static_cast<WasmAgent*>(context)->heap);
}

WasmAgent* agentOf(PrJsHeap* heap) {
    WasmAgent* agent = static_cast<WasmAgent*>(prJsHeapData(heap, &kAgentKey));
    if (agent != nullptr)
        return agent;
    agent = allocZeroed<WasmAgent>();
    agent->heap = heap;
    PrWasmStoreOptions options = prWasmStoreOptionsDefault();
    options.grownFn = entityGrown;
    options.allocateFn = allocateObject;
    options.writtenFn = objectWritten;
    options.entityCreatedFn = entityCreated;
    options.entityWrittenFn = entityWritten;
    options.interruptFn = askInterrupt;
    options.reclaimFn = reclaim;
    options.context = agent;
    // The agent's engine is its store's, which holds it. JSTag's type is the engine's first, which an engine without
    // room for another type then still has.
    PrWasmEngine* engine = prWasmEngineCreate();
    agent->store = prWasmStoreCreate(engine, &options);
    PrWasmValueType externRef = PrWasmValueType_ExternRef;
    agent->jsTagType = prWasmFuncTypeIntern(engine, &externRef, 1, nullptr, 0);
    PR_ASSERT(agent->jsTagType != nullptr);
    prWasmEngineRelease(engine);
    prJsHeapSetData(heap, &kAgentKey, agent, destroyAgent, traceAgent);
    return agent;
}

WasmAgent* agentOf(PrJsRealm* realm) {
    return agentOf(prJsRealmHeap(realm));
}

PrWasmStore* storeOf(PrJsRealm* realm) {
    return agentOf(realm)->store;
}

PrWasmEngine* engineOf(PrJsRealm* realm) {
    return prWasmStoreEngine(storeOf(realm));
}

WasmRealm* realmOf(PrJsRealm* realm) {
    return static_cast<WasmRealm*>(prJsRealmData(realm, &kRealmKey));
}

void destroyRealm(void* data) {
    prMemoryFree(data);
}

void traceRealm(void* data, PrJsTracer* tracer) {
    const WasmRealm* wasm = static_cast<const WasmRealm*>(data);
    prJsTracerVisit(tracer, wasm->errorConstructor);
    for (PrJsValue error : wasm->errors)
        prJsTracerVisit(tracer, error);
    for (PrWasmFunction* function : wasm->strings) {
        if (function != nullptr)
            prJsTracerVisitCell(tracer, cellOf(prWasmFunctionEntity(function)));
    }
}

bool typeError(PrJsRealm* realm, PrStringView message) {
    return prJsThrowError(realm, PrJsErrorKind_TypeError, message);
}

bool rangeError(PrJsRealm* realm, PrStringView message) {
    return prJsThrowError(realm, PrJsErrorKind_RangeError, message);
}

// The heap frees the store's objects, as their cells die (EntityCell), so a wrapper holds no reference.
void storeObjectRelease(void*) {}

// The wrapper of an entity's object keeps the entity's cell, which keeps the wrapper (wrapEntity).
void traceTag(void* handle, PrJsTracer* tracer) {
    prJsTracerVisitCell(tracer, cellOf(prWasmTagEntity(static_cast<PrWasmTag*>(handle))));
}

constexpr PrJsHostClass kTagClass = {.name = "WebAssembly.Tag", .releaseFn = storeObjectRelease, .traceFn = traceTag};

// A Suspending marker (wasm-js-api-2-fork-js-promise-integration/#suspending): the script function that it wraps
// ([[WrappedFunction]]).
struct Suspending {
    PrJsValue function;
};

void suspendingRelease(void* handle) {
    prMemoryFree(handle);
}

void suspendingTrace(void* handle, PrJsTracer* tracer) {
    prJsTracerVisit(tracer, static_cast<Suspending*>(handle)->function);
}

constexpr PrJsHostClass kSuspendingClass = {
    .name = "WebAssembly.Suspending",
    .releaseFn = suspendingRelease,
    .traceFn = suspendingTrace,
};

// The internal value of a SuspendedCall's wrapper that holds the promising function's promise.
constexpr uint32_t kInternalPromise = 0;

void traceRef(void* PR_NULLABLE context, PrWasmRef ref);

void suspendedCallRelease(void* handle) {
    SuspendedCall* suspended = static_cast<SuspendedCall*>(handle);
    if (WasmAgent* agent = suspended->agent) {
        // The last call takes the place of the one that goes, as the list's order means nothing.
        SuspendedCall* last = agent->suspended.last();
        agent->suspended.data[suspended->index] = last;
        last->index = suspended->index;
        agent->suspended.pop();
        if (suspended->suspension != nullptr)
            prWasmSuspensionAbandon(agent->store, suspended->suspension);
    }
    prMemoryFree(suspended);
}

// A suspended call keeps its frames, and the entities of the function that it called and of the import that it waits
// in.
void suspendedCallTrace(void* handle, PrJsTracer* tracer) {
    SuspendedCall* suspended = static_cast<SuspendedCall*>(handle);
    PrWasmVisitor visitor = visitorOf(tracer);
    if (suspended->suspension != nullptr)
        prWasmSuspensionTrace(suspended->suspension, &visitor);
    prJsTracerVisitCell(tracer, cellOf(prWasmFunctionEntity(suspended->exported->function)));
    if (suspended->host != nullptr)
        prJsTracerVisitCell(tracer, cellOf(prWasmFunctionEntity(suspended->host->host)));
}

constexpr PrJsHostClass kSuspendedCallClass = {
    .name = "WebAssembly.SuspendedCall",
    .releaseFn = suspendedCallRelease,
    .traceFn = suspendedCallTrace,
};

// An Exception's handle is its exception, a cell of the heap, which its wrapper keeps alive, and whose slot keeps the
// wrapper (wasm-js-api-2/#exception-object-cache).
void traceException(void* handle, PrJsTracer* tracer) {
    prJsTracerVisitCell(tracer, handle);
}

constexpr PrJsHostClass kExceptionClass = {
    .name = "WebAssembly.Exception",
    .releaseFn = storeObjectRelease,
    .traceFn = traceException,
};

// ---------------------------------------------------------------------------------------------------------------------
// Errors (wasm-js-api-2/#error-objects)

// Creates an error of `kind` in the realm with `message`, as its constructor would.
PrJsValue createError(PrJsRealm* realm, ErrorKind kind, PrStringView message) {
    WasmRealm* wasm = realmOf(realm);
    PrJsValue text = prJsString(prJsRealmHeap(realm), message);
    PrJsValue error = prJsUndefined();
    if (!prJsConstruct(realm, wasm->errorConstructor, &text, 1, wasm->errors[kind], &error))
        error = prJsExceptionTake(prJsRealmHeap(realm));
    return error;
}

// Throws a new error of `kind` with `message`, and returns false.
bool throwError(PrJsRealm* realm, ErrorKind kind, PrStringView message) {
    return prJsThrow(prJsRealmHeap(realm), createError(realm, kind, message));
}

bool throwException(PrJsRealm* realm, PrWasmObject* exception);

// Throws the error of a trap, and returns false: a RangeError for an exhausted stack, as script's own exhaustion
// throws, and a RuntimeError for any other. A trap of a host function keeps the exception that the host threw, and an
// exception that no handler caught is thrown as script sees it.
bool throwTrap(PrJsRealm* realm, PrWasmTrap trap) {
    if (trap == PrWasmTrap_Host)
        return false;
    if (trap == PrWasmTrap_Interrupted)
        return prJsTerminate(realm);
    if (trap == PrWasmTrap_Exception)
        return throwException(realm, prWasmStoreTakeException(storeOf(realm)));
    if (trap == PrWasmTrap_Exhaustion)
        return rangeError(realm, "Maximum call stack size exceeded");
    return throwError(realm, ErrorKind_Runtime, prWasmTrapMessage(trap));
}

// The constructor of each error, a NativeError's (ecma262/#sec-nativeerror-constructors) by the context: its ErrorKind.
// %Error% makes the object from the prototype that new.target gives, with its message and cause.
bool errorConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    WasmRealm* wasm = realmOf(realm);
    ErrorKind kind = ErrorKind(uintptr_t(context));
    PrJsValue newTarget = prJsCallNewTarget(call);
    if (prJsValueIsUndefined(newTarget))
        newTarget = wasm->errors[kind];
    PrJsValue args[2] = {prJsCallArg(call, 0), prJsCallArg(call, 1)};
    PrJsValue error = prJsUndefined();
    return prJsConstruct(realm, wasm->errorConstructor, args, prJsCallArgCount(call) < 2 ? 1 : 2,
        newTarget, &error) && prJsCallReturn(call, error);
}

// Defines the error of `kind` on the namespace, a NativeError whose prototype inherits %Error.prototype%.
void defineError(PrJsRealm* realm, WasmRealm* wasm, PrJsObject* ns, ErrorKind kind) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsValue error = wasm->errorConstructor;
    PrJsValue errorPrototype = prJsUndefined();
    prJsValueProperty(realm, error, "prototype", &errorPrototype);
    PrJsObject* prototype = prJsObjectCreateInheriting(heap, prJsValueObject(errorPrototype));
    PrJsObject* constructor = prJsObjectCreateConstructor(realm, kErrorNames[kind], 1, errorConstruct,
        reinterpret_cast<void*>(uintptr_t(kind)), prototype);
    prJsObjectSetPrototype(heap, constructor, prJsValueObject(error));
    prJsObjectDefine(heap, prototype, "name", prJsString(heap, kErrorNames[kind]), PrJsAttribute_Hidden);
    prJsObjectDefine(heap, prototype, "message", prJsString(heap, ""), PrJsAttribute_Hidden);
    prJsObjectDefine(heap, ns, kErrorNames[kind], prJsObjectValue(constructor), PrJsAttribute_Hidden);
    wasm->errors[kind] = prJsObjectValue(constructor);
}

// ---------------------------------------------------------------------------------------------------------------------
// Values (wasm-js-api-2/#tojsvalue, wasm-js-api-2/#towebassemblyvalue)

PrJsValue wrapFunction(PrJsRealm* realm, PrWasmFunction* function);

// The host value reference that holds `value`, which is not null: its bits, or a number's cell, which the current scope
// keeps until the reference is where the heap traces it.
PrWasmRef hostRefOf(PrJsHeap* heap, PrJsValue value) {
    if (!prJsValueIsNumber(value)) {
        PR_ASSERT(value.bits < kBoxWord);
        return prWasmRefFromHost(value.bits);
    }
    NumberBox* box = static_cast<NumberBox*>(prJsCellCreate(heap, &kBoxCellClass, sizeof(NumberBox)));
    box->value = value;
    prJsScopeKeepCell(heap, box);
    return prWasmRefFromHost(kBoxWord | uintptr_t(box));
}

PrJsValue hostValueOf(PrWasmRef ref) {
    uint64_t word = prWasmRefHost(ref);
    if ((word & kBoxWord) != 0)
        return reinterpret_cast<const NumberBox*>(uintptr_t(word & ~kBoxWord))->value;
    return PrJsValue{word};
}

// The opaque object that stands for a GC object, the same one while the object lives.
PrJsValue wrapObject(PrJsRealm* realm, PrWasmObject* object) {
    if (void* held = prWasmObjectSlot(object))
        return prJsObjectValue(static_cast<PrJsObject*>(held));
    PrJsObject* opaque = prJsObjectCreateOpaque(realm, &kObjectKind, object);
    prWasmObjectSetSlot(object, opaque);
    prJsCellWritten(object);
    return prJsObjectValue(opaque);
}

// The value of a reference of the any or the extern hierarchy (wasm-js-api-2/#tojsvalue): null, a number for an i31, a
// GC object's opaque object, or the host value.
PrJsValue refToJs(PrJsRealm* realm, PrWasmRef ref) {
    if (ref == 0)
        return prJsNull();
    if (prWasmRefIsI31(ref))
        return prJsNumber(double(prWasmRefI31(ref)));
    if (PrWasmObject* object = prWasmRefObject(ref))
        return wrapObject(realm, object);
    return hostValueOf(ref);
}

// The reference of the any and the extern hierarchies that holds `value`, which is not null
// (wasm-js-api-2/#towebassemblyvalue): an i31 for an integer that one holds, the GC object of its opaque object, or a
// host value. -0 is a host value, which keeps its sign.
PrWasmRef refOf(PrJsRealm* realm, PrJsValue value) {
    double number = 0;
    if (prJsValueIsNumber(value)) {
        number = prJsValueNumber(value);
        if (number >= -1073741824.0 && number <= 1073741823.0 && prF64Trunc(number) == number &&
                !(number == 0 && prF64SignBit(number)))
            return prWasmRefFromI31(int32_t(number));
    }
    if (void* object = prJsOpaqueCell(value, &kObjectKind))
        return prWasmRefFromObject(static_cast<PrWasmObject*>(object));
    return hostRefOf(prJsRealmHeap(realm), value);
}

// Returns true if a value of `type` has no value in script: a v128, or a reference of the exception hierarchy (the
// types that match v128 or exnref, wasm-js-api-2/#tojsvalue, wasm-js-api-2/#towebassemblyvalue).
bool hiddenFromScript(PrWasmEngine* engine, PrWasmValueType type) {
    if (type == PrWasmValueType_V128)
        return true;
    return prWasmValueTypeIsReference(type) && prWasmHeapTypeTop(engine, prWasmRefTypeHeap(type)) == PrWasmHeapType_Exn;
}

// Returns true if a parameter or a result of the function type has no value in script.
bool signatureHidden(PrWasmEngine* engine, const PrWasmFuncType* type) {
    for (uint32_t i = 0; i < prWasmFuncTypeParamCount(type); ++i) {
        if (hiddenFromScript(engine, prWasmFuncTypeParam(type, i)))
            return true;
    }
    for (uint32_t i = 0; i < prWasmFuncTypeResultCount(type); ++i) {
        if (hiddenFromScript(engine, prWasmFuncTypeResult(type, i)))
            return true;
    }
    return false;
}

// Throws the TypeError of a value that has no value in script (hiddenFromScript), and returns false.
bool hiddenError(PrJsRealm* realm) {
    return typeError(realm, "a v128 or an exception reference has no value in script");
}

// ToJSValue (wasm-js-api-2/#tojsvalue) of a value whose type script sees (hiddenFromScript).
PrJsValue toJs(PrJsRealm* realm, PrWasmValueType type, PrWasmValue value) {
    switch (type) {
        case PrWasmValueType_I32:
            return prJsNumber(double(value.int32));
        case PrWasmValueType_I64:
            return prJsBigIntFromInt64(prJsRealmHeap(realm), value.int64);
        case PrWasmValueType_F32:
            return prJsNumber(double(value.float32));
        case PrWasmValueType_F64:
            return prJsNumber(value.float64);
        default:
            if (prWasmHeapTypeTop(engineOf(realm), prWasmRefTypeHeap(type)) == PrWasmHeapType_Func)
                return value.funcRef != nullptr ? wrapFunction(realm, value.funcRef) : prJsNull();
            return refToJs(realm, value.ref);
    }
}

// Converts `input` to a value of `type`. Returns false, with an exception pending, if it does not convert.
bool toWasm(PrJsRealm* realm, PrJsValue input, PrWasmValueType type, PrWasmValue* out);

// The value of a table's or a global's type when none is given (wasm-js-api-2/#defaultvalue), which a reference that is
// not nullable has none of: a TypeError then.
bool defaultValue(PrJsRealm* realm, PrWasmValueType type, PrWasmValue* out) {
    *out = {};
    if (type == PrWasmValueType_ExternRef)
        return toWasm(realm, prJsUndefined(), type, out);
    if (prWasmValueTypeIsReference(type) && !prWasmRefTypeIsNullable(type))
        return typeError(realm, "the type has no default value, so a value must be given");
    return true;
}

// Reads a value type's name, as a descriptor's `value` or `element` names it. Returns None for a name that is no type.
PrWasmValueType valueTypeFromName(PrStringView name, bool references) {
    if (name == "anyfunc" || name == "funcref")
        return PrWasmValueType_FuncRef;
    if (name == "externref")
        return PrWasmValueType_ExternRef;
    if (references)
        return PrWasmValueType_None;
    if (name == "i32")
        return PrWasmValueType_I32;
    if (name == "i64")
        return PrWasmValueType_I64;
    if (name == "f32")
        return PrWasmValueType_F32;
    if (name == "f64")
        return PrWasmValueType_F64;
    if (name == "v128")
        return PrWasmValueType_V128;
    return PrWasmValueType_None;
}

// ---------------------------------------------------------------------------------------------------------------------
// Exported functions (wasm-js-api-2/#exported-function)

// The values of a call of an exported function: room for the larger of its arguments and its results, in `local` for a
// function of few. `data` is valid until reset.
struct CallValues {
    PrWasmValue local[16];
    PrWasmValue* data;

    void init(const ExportedFunction* exported) {
        data = local;
        uint32_t width = exported->params > exported->results ? exported->params : exported->results;
        if (width > countOf(local))
            data = static_cast<PrWasmValue*>(prMemoryAlloc(size_t(width) * sizeof(PrWasmValue)));
    }
    void reset() {
        if (data != local)
            prMemoryFree(data);
        data = local;
    }
};

// Converts a call's arguments to an exported function's parameters
// (wasm-js-api-2-fork-js-promise-integration/#coerce-javascript-arguments).
bool readArguments(PrJsCall* call, const ExportedFunction* exported, PrWasmValue* values) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (exported->hidden)
        return typeError(realm, "the function takes or returns a v128 or an exception reference, which script cannot");
    for (uint32_t i = 0; i < exported->params; ++i) {
        if (!toWasm(realm, prJsCallArg(call, i), prWasmFuncTypeParam(exported->type, i), &values[i]))
            return false;
    }
    return true;
}

// The value of an exported function's results: undefined for none, its one result, or an array of them.
PrJsValue resultsToJs(PrJsRealm* realm, const ExportedFunction* exported, const PrWasmValue* values) {
    if (exported->results == 0)
        return prJsUndefined();
    if (exported->results == 1)
        return toJs(realm, prWasmFuncTypeResult(exported->type, 0), values[0]);
    PrJsObject* array = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < exported->results; ++i)
        prJsArrayPush(array, toJs(realm, prWasmFuncTypeResult(exported->type, i), values[i]));
    return prJsObjectValue(array);
}

bool callFunction(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    const ExportedFunction* exported = static_cast<const ExportedFunction*>(context);
    CallValues values;
    values.init(exported);
    bool ok = readArguments(call, exported, values.data);
    if (ok) {
        PrWasmTrap trap = prWasmFunctionCall(exported->store, exported->function, values.data);
        if (trap != PrWasmTrap_None)
            ok = throwTrap(realm, trap);
        else if (exported->results == 1)
            prJsCallReturn(call, toJs(realm, prWasmFuncTypeResult(exported->type, 0), values.data[0]));
        else if (exported->results != 0)
            prJsCallReturn(call, resultsToJs(realm, exported, values.data));
    }
    values.reset();
    return ok;
}

// The function's object, the same one while the store lives: a function of the realm that first asked, named by the
// function's index, which takes as many arguments as the function's parameters.
PrJsValue wrapFunction(PrJsRealm* realm, PrWasmFunction* function) {
    if (const ExportedFunction* held = static_cast<const ExportedFunction*>(prWasmFunctionSlot(function)))
        return held->object;
    WasmAgent* agent = agentOf(realm);
    const PrWasmFuncType* type = prWasmFunctionType(function);
    ExportedFunction* exported = allocZeroed<ExportedFunction>();
    *exported = {
        .function = function,
        .store = agent->store,
        .type = type,
        .params = prWasmFuncTypeParamCount(type),
        .results = prWasmFuncTypeResultCount(type),
        .hidden = signatureHidden(engineOf(realm), type),
    };
    char name[24];
    PrRawString text = prRawStringNull();
    prRawStringAppendU64(&text, prWasmFunctionIndex(function), 10);
    PrStringView view = prRawStringView(&text);
    prMemCopy(name, view.data, view.size);
    // The function's object and its entity's cell keep each other.
    EntityCell* cell = cellOf(prWasmFunctionEntity(function));
    PrJsObject* object = prJsObjectCreateFunctionHolding(realm, {name, view.size}, exported->params, callFunction,
        exported, opaqueOf(realm, cell));
    prRawStringReset(&text);
    exported->object = prJsObjectValue(object);
    cell->exported.push(exported);
    prJsCellWritten(cell);
    prWasmFunctionSetSlot(function, exported);
    return prJsObjectValue(object);
}

// The record of an exported function's object, or null for any other value.
const ExportedFunction* PR_NULLABLE exportedRecord(PrJsValue value) {
    PrJsObject* object = prJsValueObject(value);
    if (object == nullptr)
        return nullptr;
    return static_cast<const ExportedFunction*>(prJsFunctionHostContext(object, callFunction));
}

PrWasmFunction* PR_NULLABLE exportedFunction(PrJsValue value) {
    const ExportedFunction* exported = exportedRecord(value);
    return exported != nullptr ? exported->function : nullptr;
}

// Converts `input` to a reference of `type`, by the type's hierarchy: an exported function of a function type, any
// value for an extern type, and a value whose reference matches the type for an any type. Null is a value only of a
// nullable type, and the only value of a bottom type.
bool toWasmRef(PrJsRealm* realm, PrJsValue input, PrWasmValueType type, PrWasmValue* out) {
    PrWasmEngine* engine = engineOf(realm);
    PrWasmHeapType heap = prWasmRefTypeHeap(type);
    if (prJsValueIsNull(input))
        return prWasmRefTypeIsNullable(type) || typeError(realm, "the value is null, which the type does not allow");
    switch (prWasmHeapTypeTop(engine, heap)) {
        case PrWasmHeapType_Func: {
            out->funcRef = exportedFunction(input);
            if (out->funcRef == nullptr || heap == PrWasmHeapType_NoFunc)
                return typeError(realm, "the value is not a WebAssembly function of the type");
            const PrWasmFuncType* expected = prWasmHeapTypeFuncType(engine, heap);
            if (expected != nullptr && !prWasmFuncTypeMatches(prWasmFunctionType(out->funcRef), expected))
                return typeError(realm, "the function's type does not match");
            return true;
        }
        case PrWasmHeapType_Extern:
            if (heap == PrWasmHeapType_NoExtern)
                return typeError(realm, "the value is not null");
            out->ref = refOf(realm, input);
            return true;
        case PrWasmHeapType_Any:
            out->ref = refOf(realm, input);
            return prWasmRefMatches(engine, out->ref, type) || typeError(realm, "the value is not of the type");
        default:
            return typeError(realm, "the reference type is not supported");
    }
}

bool toWasm(PrJsRealm* realm, PrJsValue input, PrWasmValueType type, PrWasmValue* out) {
    *out = {};
    if (hiddenFromScript(engineOf(realm), type))
        return hiddenError(realm);
    switch (type) {
        case PrWasmValueType_I32: {
            // ToInt32 (ecma262/#sec-toint32), which a number in the range of an i32 truncates to.
            if (prJsValueIsNumber(input)) {
                double number = prJsValueNumber(input);
                if (number > -2147483649.0 && number < 2147483648.0) {
                    out->int32 = int32_t(number);
                    return true;
                }
            }
            double number = 0;
            if (!prJsValueToNumber(realm, input, &number))
                return false;
            if (!prF64IsFinite(number))
                number = 0;
            double truncated = prF64Trunc(number);
            double modulo = prF64Fmod(truncated, 4294967296.0);
            if (modulo < 0)
                modulo += 4294967296.0;
            out->int32 = int32_t(uint32_t(modulo));
            return true;
        }
        case PrWasmValueType_I64:
            return prJsValueToBigInt64(realm, input, &out->int64);
        case PrWasmValueType_F32: {
            double number = 0;
            if (!prJsValueToNumber(realm, input, &number))
                return false;
            out->float32 = float(number);
            return true;
        }
        case PrWasmValueType_F64:
            return prJsValueToNumber(realm, input, &out->float64);
        default:
            return toWasmRef(realm, input, type, out);
    }
}

// Collects the items of an iterable that a script function returned into an array.
bool collectResult(void* PR_NULLABLE context, PrJsValue item) {
    prJsArrayPush(static_cast<PrJsObject*>(context), item);
    return true;
}

// The store's exception that the pending script exception becomes, which it gives up (coerce a JavaScript exception,
// wasm-js-api-2-fork-js-promise-integration/#coerce-a-javascript-exception): a WebAssembly.Exception's own exception,
// or one of JSTag that holds the value. Null for an interrupt, which stays pending and which no handler of the store's
// code catches, or for an exception that cannot be allocated.
PrWasmObject* PR_NULLABLE storeException(PrJsRealm* realm) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    if (prJsExceptionTerminates(heap))
        return nullptr;
    PrJsValue thrown = prJsExceptionTake(heap);
    WasmAgent* agent = agentOf(realm);
    PrWasmObject* exception = static_cast<PrWasmObject*>(prJsValueHandle(thrown, &kExceptionClass));
    if (exception != nullptr)
        return exception;
    PrWasmValue payload = {};
    if (!prJsValueIsNull(thrown))
        payload.ref = refOf(realm, thrown);
    return prWasmObjectCreateException(agent->store, agent->jsTag, &payload);
}

// Throws the pending script exception into the store, as the call of an import that threw it ends
// (wasm-js-api-2/#call-an-exported-function).
void throwIntoStore(PrJsRealm* realm) {
    if (PrWasmObject* exception = storeException(realm))
        prWasmStoreThrow(agentOf(realm)->store, exception);
}

// Converts what a script function returned to the results of a host function's type (coerce a JavaScript return,
// wasm-js-api-2-fork-js-promise-integration/#coerce-a-javascript-return): nothing, its one result, or an iterable of
// exactly as many values.
bool hostResults(PrJsRealm* realm, const PrWasmFuncType* type, PrJsValue returned, PrWasmValue* values) {
    uint32_t results = prWasmFuncTypeResultCount(type);
    if (results == 1)
        return toWasm(realm, returned, prWasmFuncTypeResult(type, 0), &values[0]);
    if (results == 0)
        return true;
    // The returned iterable is read whole before any of its items converts (wasm-js-api-2/#run-a-host-function).
    PrJsObject* items = prJsObjectCreateArray(realm);
    if (!prJsValueSequence(realm, returned, collectResult, items))
        return false;
    PrJsValue length = prJsUndefined();
    if (!prJsValueProperty(realm, prJsObjectValue(items), "length", &length))
        return false;
    if (prJsValueNumber(length) != double(results))
        return typeError(realm, "the function returned another number of results than its type has");
    for (uint32_t i = 0; i < results; ++i) {
        PrJsValue item = prJsUndefined();
        if (!prJsValueIndex(realm, prJsObjectValue(items), i, &item) ||
                !toWasm(realm, item, prWasmFuncTypeResult(type, i), &values[i]))
            return false;
    }
    return true;
}

// Calls a host import's script function with the arguments that `values` holds.
bool callScript(const HostImport* host, const PrWasmValue* values, PrJsValue* returned) {
    PrJsRealm* realm = host->realm;
    if (signatureHidden(engineOf(realm), host->type))
        return typeError(realm, "the function takes or returns a v128 or an exception reference, which script cannot");
    uint32_t params = prWasmFuncTypeParamCount(host->type);
    RawArray<PrJsValue> arguments{};
    for (uint32_t i = 0; i < params; ++i)
        arguments.push(toJs(realm, prWasmFuncTypeParam(host->type, i), values[i]));
    bool ok = prJsCallback(realm, host->incumbent, host->function, prJsUndefined(), arguments.data, params, returned);
    arguments.reset();
    return ok;
}

// Suspends the call that reached a suspending function until the promise of what its script function returned settles,
// which the promising function that made the call awaits
// (wasm-js-api-2-fork-js-promise-integration/#create-a-suspending-function). Returns true with the promise pending in
// the agent, or false with a script exception pending if the promise could not be made.
bool suspendOn(const HostImport* host, PrJsValue returned) {
    PrJsRealm* realm = host->realm;
    WasmAgent* agent = agentOf(realm);
    PrJsObject* promise = nullptr;
    if (!prJsPromiseFromValue(realm, returned, &promise))
        return false;
    PR_ASSERT(agent->awaited == nullptr);
    agent->awaited = prJsRootCreate(agent->heap, prJsObjectValue(promise));
    agent->awaiting = host;
    prWasmStoreSuspend(agent->store);
    return true;
}

// The host function of a script function that an instance imports. A suspending function's call that cannot suspend
// throws a SuspendError, which the store's code can catch, before its script runs.
bool callHost(void* PR_NULLABLE context, PrWasmFunction* function, PrWasmValue* values) {
    HostImport* host = static_cast<HostImport*>(context);
    PrJsRealm* realm = host->realm;
    PrJsHeap* heap = prJsRealmHeap(realm);
    uint32_t scope = prJsScopeBegin(heap);
    // The function's cell, which owns the import, lives through the call: a table or a reference that wasm called it
    // through is no root, and script can let go of it while the call runs.
    prJsScopeKeepCell(heap, cellOf(prWasmFunctionEntity(function)));
    PrJsValue returned = prJsUndefined();
    bool ok = false;
    if (host->suspending && !prWasmStoreCanSuspend(agentOf(realm)->store))
        throwError(realm, ErrorKind_Suspend, "the call is not a promising function's, or script runs within it");
    else
        ok = callScript(host, values, &returned);
    bool suspended = false;
    if (ok && host->suspending) {
        suspended = suspendOn(host, returned);
        ok = false;
    } else if (ok) {
        ok = hostResults(realm, host->type, returned, values);
    }
    if (!ok && !suspended)
        throwIntoStore(realm);
    prJsScopeEnd(heap, scope);
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Conversions of the interface's arguments

// Reads a BufferSource (webidl/#BufferSource), whose bytes are valid until script runs.
bool readBytes(PrJsRealm* realm, PrJsValue value, PrByteView* out) {
    if (!prJsValueBytes(value, false, out))
        return typeError(realm, "the argument is not an ArrayBuffer or a view of one, unshared");
    return true;
}

// [EnforceRange] unsigned long (webidl/#EnforceRange), up to `largest`.
bool enforceRange(PrJsRealm* realm, PrJsValue value, double largest, double* out) {
    double number = 0;
    if (!prJsValueToNumber(realm, value, &number))
        return false;
    if (!prF64IsFinite(number))
        return typeError(realm, "the value is not a finite number");
    number = prF64Trunc(number);
    if (number < 0 || number > largest)
        return typeError(realm, "the value is out of range");
    *out = number == 0 ? 0 : number;
    return true;
}

// Reads a dictionary member that is a string, which `given` tells whether the dictionary has.
bool readString(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, PrRawString* out, bool* given) {
    PrJsValue value = prJsUndefined();
    if (!prJsValueProperty(realm, dictionary, name, &value))
        return false;
    *given = !prJsValueIsUndefined(value);
    if (!*given)
        return true;
    PrStringView text = {};
    if (!prJsValueToString(realm, value, &text))
        return false;
    *out = prRawStringCopy(text);
    return true;
}

// Converts an address or a size of `address`'s type: a Number with [EnforceRange] for i32, and a BigInt for i64.
bool readAddressValue(PrJsRealm* realm, PrJsValue value, PrWasmAddress address, double* out) {
    if (address == PrWasmAddress_I32)
        return enforceRange(realm, value, 4294967295.0, out);
    // An i64 address is a BigInt in [0, 2^64), and any other value a TypeError (wasm-js-api-2/#addressvaluetou64).
    uint64_t number = 0;
    bool exact = false;
    if (!prJsValueToBigUint64Exact(realm, value, &number, &exact))
        return false;
    if (!exact)
        return typeError(realm, "the address is not in the range of an i64 address");
    *out = double(number);
    return true;
}

PrJsValue addressValue(PrJsRealm* realm, uint64_t value, PrWasmAddress address) {
    if (address == PrWasmAddress_I32)
        return prJsNumber(double(value));
    return prJsBigIntFromUint64(prJsRealmHeap(realm), value);
}

// Reads the limits of a memory's or a table's descriptor, `initial` and `maximum` as addresses of `address`'s type,
// each at most `largest`.
bool readLimits(PrJsRealm* realm, PrJsValue descriptor, PrWasmAddress address, double largest, PrWasmLimits* limits) {
    PrJsValue initial = prJsUndefined();
    if (!prJsValueProperty(realm, descriptor, "initial", &initial))
        return false;
    double min = 0;
    if (prJsValueIsUndefined(initial))
        return typeError(realm, "the descriptor has no initial size");
    if (!readAddressValue(realm, initial, address, &min))
        return false;
    PrJsValue maximum = prJsUndefined();
    if (!prJsValueProperty(realm, descriptor, "maximum", &maximum))
        return false;
    double max = 0;
    limits->hasMax = !prJsValueIsUndefined(maximum);
    if (limits->hasMax && !readAddressValue(realm, maximum, address, &max))
        return false;
    if (min > largest || (limits->hasMax && max > largest))
        return rangeError(realm, "the limits are past the largest size");
    if (limits->hasMax && max < min)
        return rangeError(realm, "the maximum is below the initial size");
    limits->min = uint64_t(min);
    limits->max = uint64_t(max);
    return true;
}

// Reads a descriptor's `address`, i32 if it is not given.
bool readAddress(PrJsRealm* realm, PrJsValue descriptor, PrWasmAddress* out) {
    PrRawString address = prRawStringNull();
    bool given = false;
    if (!readString(realm, descriptor, "address", &address, &given))
        return false;
    *out = PrWasmAddress_I32;
    PrStringView text = prRawStringView(&address);
    bool known = !given || text == "i32" || text == "i64";
    if (given && text == "i64")
        *out = PrWasmAddress_I64;
    prRawStringReset(&address);
    return known || typeError(realm, "the address type is not i32 or i64");
}

// The descriptor argument of a constructor, which is an object.
bool readDescriptor(PrJsRealm* realm, PrJsCall* call, PrJsValue* out) {
    *out = prJsCallArg(call, 0);
    if (prJsValueObject(*out) == nullptr)
        return typeError(realm, "the descriptor is not an object");
    return true;
}

// The wrapper of an entity's object (`handle`), the same while the entity lives, as wasm-js-api-2's caches ask: the
// entity's cell keeps it, and it keeps the cell (traceMemory and the rest).
PrJsValue wrapEntity(PrJsRealm* realm, const PrJsHostClass* hostClass, void* handle, PrWasmEntity* entity) {
    EntityCell* cell = cellOf(entity);
    if (!prJsValueIsUndefined(cell->wrapper))
        return cell->wrapper;
    cell->wrapper = prJsObjectValue(prJsWrap(realm, hostClass, handle));
    prJsCellWritten(cell);
    return cell->wrapper;
}

// ---------------------------------------------------------------------------------------------------------------------
// Modules (wasm-js-api-2/#modules)

void moduleRetain(void* handle) {
    prWasmModuleRetain(static_cast<const PrWasmModule*>(handle));
}

void moduleRelease(void* handle) {
    prWasmModuleRelease(static_cast<const PrWasmModule*>(handle));
}

constexpr PrJsHostClass kModuleClass =
    {.name = "WebAssembly.Module", .retainFn = moduleRetain, .releaseFn = moduleRelease};

void traceInstance(void* handle, PrJsTracer* tracer) {
    prJsTracerVisitCell(tracer, cellOf(prWasmInstanceEntity(static_cast<PrWasmInstance*>(handle))));
}

void traceMemory(void* handle, PrJsTracer* tracer) {
    prJsTracerVisitCell(tracer, cellOf(prWasmMemoryEntity(static_cast<PrWasmMemory*>(handle))));
}

void traceTable(void* handle, PrJsTracer* tracer) {
    prJsTracerVisitCell(tracer, cellOf(prWasmTableEntity(static_cast<PrWasmTable*>(handle))));
}

void traceGlobal(void* handle, PrJsTracer* tracer) {
    prJsTracerVisitCell(tracer, cellOf(prWasmGlobalEntity(static_cast<PrWasmGlobal*>(handle))));
}

constexpr PrJsHostClass kInstanceClass = {
    .name = "WebAssembly.Instance",
    .releaseFn = storeObjectRelease,
    .traceFn = traceInstance,
};
constexpr PrJsHostClass kMemoryClass = {
    .name = "WebAssembly.Memory",
    .releaseFn = storeObjectRelease,
    .traceFn = traceMemory,
};
constexpr PrJsHostClass kTableClass = {
    .name = "WebAssembly.Table",
    .releaseFn = storeObjectRelease,
    .traceFn = traceTable,
};
constexpr PrJsHostClass kGlobalClass = {
    .name = "WebAssembly.Global",
    .releaseFn = storeObjectRelease,
    .traceFn = traceGlobal,
};

// The internal value of an Instance's wrapper that holds its exports object.
constexpr uint32_t kInternalExports = 0;

const PrWasmModule* PR_NULLABLE moduleOf(PrJsValue value) {
    return static_cast<const PrWasmModule*>(prJsValueHandle(value, &kModuleClass));
}

// The builtin sets that a module's options enable (wasm-js-api-2/#dom-webassemblycompileoptions-builtins), of the sets
// that the binding knows: js-string's, or none. A list that names any set twice fails validation
// (wasm-js-api-2/#validate-builtin-set-names), and a name of no set is ignored.
enum {
    BuiltinSets_None,
    BuiltinSets_Strings,
    BuiltinSets_Duplicate,
};
typedef uint8_t BuiltinSets;

// The options that a module compiles with (wasm-js-api-2/#dictdef-webassemblycompileoptions), which its object keeps as
// [[BuiltinSets]] and [[ImportedStringModule]]: the builtin sets, and the module name that string constants are
// imported from, a string, or null for none.
struct CompileOptions {
    BuiltinSets builtins;
    PrJsValue constants;
};

// The internal values of a Module's wrapper that hold its options.
constexpr uint32_t kInternalBuiltins = 0;
constexpr uint32_t kInternalConstants = 1;

// Converts a value to a USVString (webidl/#es-USVString), whose lone surrogates become U+FFFD, in the current scope.
bool readUsvString(PrJsRealm* realm, PrJsValue value, PrJsValue* out) {
    PrStringView text = {};
    if (!prJsValueToString(realm, value, &text))
        return false;
    PrTextBuffer scratch = {};
    *out = prJsString(prJsRealmHeap(realm), prTextBufferUtf8FromWtf8(&scratch, text));
    prTextBufferReset(&scratch);
    return true;
}

// The names of the builtin sets that a sequence lists.
struct BuiltinSetNames {
    PrJsRealm* realm;
    RawArray<PrJsValue> names;
};

bool readBuiltinSetName(void* PR_NULLABLE context, PrJsValue value) {
    BuiltinSetNames* read = static_cast<BuiltinSetNames*>(context);
    PrJsValue name = prJsUndefined();
    if (!readUsvString(read->realm, value, &name))
        return false;
    read->names.push(name);
    return true;
}

// Converts a WebAssemblyCompileOptions dictionary (webidl/#js-dictionary), whose members are read in order of their
// names, in the current scope.
bool readCompileOptions(PrJsRealm* realm, PrJsValue value, CompileOptions* out) {
    *out = {.builtins = BuiltinSets_None, .constants = prJsNull()};
    if (prJsValueIsUndefined(value) || prJsValueIsNull(value))
        return true;
    if (prJsValueObject(value) == nullptr)
        return typeError(realm, "the options are not an object");
    PrJsValue builtins = prJsUndefined();
    if (!prJsValueProperty(realm, value, "builtins", &builtins))
        return false;
    if (!prJsValueIsUndefined(builtins)) {
        BuiltinSetNames read = {.realm = realm, .names = {}};
        bool ok = prJsValueSequence(realm, builtins, readBuiltinSetName, &read);
        for (uint32_t i = 0; ok && i < read.names.count; ++i) {
            PrJsValue name = read.names.data[i];
            for (uint32_t j = 0; j < i; ++j) {
                if (prJsStringEquals(read.names.data[j], name))
                    out->builtins = BuiltinSets_Duplicate;
            }
            if (out->builtins == BuiltinSets_None && prJsStringView(name) == "js-string")
                out->builtins = BuiltinSets_Strings;
        }
        read.names.reset();
        if (!ok)
            return false;
    }
    PrJsValue constants = prJsUndefined();
    if (!prJsValueProperty(realm, value, "importedStringConstants", &constants))
        return false;
    if (prJsValueIsUndefined(constants) || prJsValueIsNull(constants))
        return true;
    return readUsvString(realm, constants, &out->constants);
}

// Converts the arguments of an operation that compiles bytes with options, in order, as Web IDL does: the BufferSource,
// whose bytes are read only once script no longer runs, and then the options.
bool readCompileArguments(PrJsRealm* realm, PrJsValue bytes, PrJsValue options, CompileOptions* out) {
    PrByteView view = {};
    return readBytes(realm, bytes, &view) && readCompileOptions(realm, options, out);
}

// Returns true if an import is a string constant (wasm-js-api-2/#instantiate-imported-strings): one of the module that
// the options name.
bool isStringConstant(const CompileOptions& options, PrWasmImport imported) {
    return !prJsValueIsNull(options.constants) && prJsStringView(options.constants) == imported.module;
}

const PrWasmFuncType* PR_NULLABLE stringBuiltinType(WasmAgent* agent, uint32_t index);
uint32_t findStringBuiltin(const CompileOptions& options, PrWasmImport imported);

// The type of a string constant (wasm-js-api-2/#validate-builtins-and-imported-string-for-a-webassembly-module), which
// an import of one must match: global const (ref extern).
constexpr PrWasmValueType kStringType = prWasmRefType(PrWasmHeapType_Extern, false);

// Validates builtins and imported strings
// (wasm-js-api-2/#validate-builtins-and-imported-string-for-a-webassembly-module): the options name no builtin set
// twice, an import of a string constant is an immutable global that a string matches, and an import of a builtin is a
// function of the builtin's type. A builtin's type is final and of its own recursive group, so that no other type
// matches it.
bool validateOptions(PrJsRealm* realm, const PrWasmModule* module, const CompileOptions& options) {
    if (options.builtins == BuiltinSets_Duplicate)
        return false;
    WasmAgent* agent = agentOf(realm);
    for (uint32_t i = 0; i < prWasmModuleImportCount(module); ++i) {
        PrWasmImport imported = prWasmModuleImport(module, i);
        if (isStringConstant(options, imported)) {
            if (imported.type.kind != PrWasmExternKind_Global || imported.type.global.isMutable ||
                    !prWasmValueTypeMatches(engineOf(realm), kStringType, imported.type.global.value))
                return false;
            continue;
        }
        uint32_t builtin = findStringBuiltin(options, imported);
        if (builtin != kStringBuiltinCount && (imported.type.kind != PrWasmExternKind_Function ||
                imported.type.function != stringBuiltinType(agent, builtin)))
            return false;
    }
    return true;
}

// Compiles the BufferSource `bytes` into a module, and validates its imports against the options, which are read.
// Returns null, with a TypeError or a CompileError pending, if it does not compile.
const PrWasmModule* PR_NULLABLE compile(PrJsRealm* realm, PrJsValue bytes, const CompileOptions& options) {
    PrByteView view = {};
    if (!readBytes(realm, bytes, &view))
        return nullptr;
    const PrWasmModule* module = nullptr;
    PrRawString error = prRawStringNull();
    if (prWasmModuleCreate(engineOf(realm), view, &module, &error) != PrStatus_Ok)
        throwError(realm, ErrorKind_Compile, prRawStringView(&error));
    prRawStringReset(&error);
    if (module != nullptr && !validateOptions(realm, module, options)) {
        prWasmModuleRelease(module);
        module = nullptr;
        throwError(realm, ErrorKind_Compile, "the builtins or the string constants that the module imports do not validate");
    }
    return module;
}

// The wrapper of a module that the caller holds a reference to, which the wrapper takes the place of, with the options
// that it compiled with (wasm-js-api-2/#construct-a-webassembly-module-object).
PrJsValue wrapModule(PrJsRealm* realm, const PrWasmModule* module, const CompileOptions& options) {
    PrJsObject* wrapper = prJsWrap(realm, &kModuleClass, const_cast<PrWasmModule*>(module));
    prWasmModuleRelease(module);
    prJsWrapperSetInternal(wrapper, kInternalBuiltins, prJsNumber(options.builtins));
    prJsWrapperSetInternal(wrapper, kInternalConstants, options.constants);
    return prJsObjectValue(wrapper);
}

// The options that a Module's wrapper keeps.
CompileOptions moduleOptions(PrJsValue moduleObject) {
    const PrJsObject* wrapper = prJsValueObject(moduleObject);
    return {
        .builtins = BuiltinSets(prJsValueNumber(prJsWrapperInternal(wrapper, kInternalBuiltins))),
        .constants = prJsWrapperInternal(wrapper, kInternalConstants),
    };
}

bool moduleConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "WebAssembly.Module is called without new");
    CompileOptions options = {};
    if (!readCompileArguments(realm, prJsCallArg(call, 0), prJsCallArg(call, 1), &options))
        return false;
    const PrWasmModule* module = compile(realm, prJsCallArg(call, 0), options);
    return module != nullptr && prJsCallReturn(call, wrapModule(realm, module, options));
}

PrStringView kindName(PrWasmExternKind kind) {
    switch (kind) {
        case PrWasmExternKind_Function:
            return "function";
        case PrWasmExternKind_Table:
            return "table";
        case PrWasmExternKind_Memory:
            return "memory";
        case PrWasmExternKind_Tag:
            return "tag";
        default:
            return "global";
    }
}

bool readModule(PrJsRealm* realm, PrJsValue value, const PrWasmModule** out) {
    *out = moduleOf(value);
    return *out != nullptr || typeError(realm, "the argument is not a WebAssembly.Module");
}

// The descriptors of a module's exports or imports, as Module.exports and Module.imports list them.
bool moduleDescriptors(PrJsCall* call, bool imports) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsHeap* heap = prJsRealmHeap(realm);
    const PrWasmModule* module = nullptr;
    if (!readModule(realm, prJsCallArg(call, 0), &module))
        return false;
    PrJsObject* array = prJsObjectCreateArray(realm);
    uint32_t count = imports ? prWasmModuleImportCount(module) : prWasmModuleExportCount(module);
    CompileOptions options = moduleOptions(prJsCallArg(call, 0));
    for (uint32_t i = 0; i < count; ++i) {
        // The imports of builtins and string constants, which instantiation supplies, are not listed.
        if (imports && (isStringConstant(options, prWasmModuleImport(module, i)) ||
                findStringBuiltin(options, prWasmModuleImport(module, i)) != kStringBuiltinCount))
            continue;
        PrJsObject* descriptor = prJsObjectCreateInheriting(heap, prJsRealmObjectPrototype(realm));
        if (imports) {
            PrWasmImport imported = prWasmModuleImport(module, i);
            prJsObjectDefine(heap, descriptor, "module", prJsString(heap, imported.module), PrJsAttribute_All);
            prJsObjectDefine(heap, descriptor, "name", prJsString(heap, imported.name), PrJsAttribute_All);
            prJsObjectDefine(heap, descriptor, "kind", prJsString(heap, kindName(imported.type.kind)),
                PrJsAttribute_All);
        } else {
            PrWasmExport exported = prWasmModuleExport(module, i);
            prJsObjectDefine(heap, descriptor, "name", prJsString(heap, exported.name), PrJsAttribute_All);
            prJsObjectDefine(heap, descriptor, "kind", prJsString(heap, kindName(exported.type.kind)),
                PrJsAttribute_All);
        }
        prJsArrayPush(array, prJsObjectValue(descriptor));
    }
    return prJsCallReturn(call, prJsObjectValue(array));
}

// Module.exports (wasm-js-api-2/#dom-module-exports).
bool moduleExports(void* PR_NULLABLE, PrJsCall* call) {
    return moduleDescriptors(call, false);
}

// Module.imports (wasm-js-api-2/#dom-module-imports).
bool moduleImports(void* PR_NULLABLE, PrJsCall* call) {
    return moduleDescriptors(call, true);
}

// Module.customSections (wasm-js-api-2/#dom-module-customsections).
bool moduleCustomSections(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    const PrWasmModule* module = nullptr;
    PrStringView name = {};
    if (!readModule(realm, prJsCallArg(call, 0), &module) || !prJsValueToString(realm, prJsCallArg(call, 1), &name))
        return false;
    PrJsObject* array = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < prWasmModuleCustomSectionCount(module); ++i) {
        PrWasmCustomSection section = prWasmModuleCustomSection(module, i);
        if (section.name != name)
            continue;
        PrJsObject* buffer = prJsObjectCreateArrayBuffer(realm, section.contents);
        prJsArrayPush(array, prJsObjectValue(buffer));
    }
    return prJsCallReturn(call, prJsObjectValue(array));
}

// ---------------------------------------------------------------------------------------------------------------------
// Memories (wasm-js-api-2/#memories)

PrJsValue wrapMemory(PrJsRealm* realm, PrWasmMemory* memory) {
    return wrapEntity(realm, &kMemoryClass, memory, prWasmMemoryEntity(memory));
}

bool memoryConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "WebAssembly.Memory is called without new");
    PrJsValue descriptor = prJsUndefined();
    PrWasmLimits limits = {};
    PrWasmAddress address = PrWasmAddress_I32;
    PrJsValue shared = prJsUndefined();
    if (!readDescriptor(realm, call, &descriptor) || !readAddress(realm, descriptor, &address) ||
            !readLimits(realm, descriptor, address, kPrWasmMaxPages, &limits) ||
            !prJsValueProperty(realm, descriptor, "shared", &shared))
        return false;
    if (address != PrWasmAddress_I32)
        return typeError(realm, "64-bit memories are not supported");
    if (prJsValueToBoolean(shared))
        return typeError(realm, "shared memories are not supported");
    PrWasmMemory* memory = prWasmMemoryCreate(storeOf(realm), limits);
    if (memory == nullptr)
        return rangeError(realm, "could not allocate memory");
    return prJsCallReturn(call, wrapMemory(realm, memory));
}

// Memory.prototype.buffer (wasm-js-api-2/#dom-memory-buffer): the memory's bytes, as one ArrayBuffer until the memory
// grows.
bool memoryBuffer(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrWasmMemory* memory = static_cast<PrWasmMemory*>(prJsCallThisHandle(call, &kMemoryClass));
    if (memory == nullptr)
        return false;
    // The buffer keeps the memory, whose bytes it is, and the memory keeps the buffer until it grows.
    EntityCell* cell = cellOf(prWasmMemoryEntity(memory));
    if (!prJsValueIsUndefined(cell->buffer))
        return prJsCallReturn(call, cell->buffer);
    PrJsObject* buffer = prJsObjectCreateArrayBufferOver(realm, prWasmMemoryData(memory),
        size_t(prWasmMemorySize(memory)), &kMemoryDetachKey, opaqueOf(realm, cell));
    cell->buffer = prJsObjectValue(buffer);
    prJsCellWritten(cell);
    return prJsCallReturn(call, cell->buffer);
}

// Memory.prototype.grow (wasm-js-api-2/#dom-memory-grow).
bool memoryGrow(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrWasmMemory* memory = static_cast<PrWasmMemory*>(prJsCallThisHandle(call, &kMemoryClass));
    double delta = 0;
    if (memory == nullptr || !enforceRange(realm, prJsCallArg(call, 0), 4294967295.0, &delta))
        return false;
    uint64_t old = 0;
    if (!prWasmMemoryGrow(memory, uint64_t(delta), &old))
        return rangeError(realm, "the memory cannot grow past its maximum");
    return prJsCallReturn(call, prJsNumber(double(old)));
}

// ---------------------------------------------------------------------------------------------------------------------
// Tables (wasm-js-api-2/#tables)

PrJsValue wrapTable(PrJsRealm* realm, PrWasmTable* table) {
    return wrapEntity(realm, &kTableClass, table, prWasmTableEntity(table));
}

// Reads the value of the argument `index`, or the default value of `type` if it is not given or undefined.
bool readElement(PrJsRealm* realm, PrJsCall* call, uint32_t index, PrWasmValueType type, PrWasmValue* out) {
    PrJsValue value = prJsCallArg(call, index);
    if (prJsValueIsUndefined(value))
        return defaultValue(realm, type, out);
    return toWasm(realm, value, type, out);
}

bool tableConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "WebAssembly.Table is called without new");
    PrJsValue descriptor = prJsUndefined();
    PrWasmAddress address = PrWasmAddress_I32;
    if (!readDescriptor(realm, call, &descriptor) || !readAddress(realm, descriptor, &address))
        return false;
    PrRawString element = prRawStringNull();
    bool given = false;
    if (!readString(realm, descriptor, "element", &element, &given))
        return false;
    PrWasmTableType type = {.element = valueTypeFromName(prRawStringView(&element), true), .address = address};
    prRawStringReset(&element);
    if (!given)
        return typeError(realm, "the descriptor has no element type");
    if (type.element == PrWasmValueType_None)
        return typeError(realm, "the element type is not funcref or externref");
    PrWasmValue initial = {};
    if (!readLimits(realm, descriptor, address, kMaxTableElements, &type.limits) ||
            !readElement(realm, call, 1, type.element, &initial))
        return false;
    // The descriptor's initial size is at most the engine's limit (readLimits).
    PrWasmTable* table = prWasmTableCreate(storeOf(realm), type, initial);
    PR_ASSERT(table != nullptr);
    return prJsCallReturn(call, wrapTable(realm, table));
}

PrWasmTable* PR_NULLABLE thisTable(PrJsCall* call) {
    return static_cast<PrWasmTable*>(prJsCallThisHandle(call, &kTableClass));
}

// Table.prototype.length (wasm-js-api-2/#dom-table-length).
bool tableLength(void* PR_NULLABLE, PrJsCall* call) {
    PrWasmTable* table = thisTable(call);
    return table != nullptr &&
        prJsCallReturn(call, addressValue(prJsCallRealm(call), prWasmTableSize(table), prWasmTableType(table).address));
}

// Reads argument 0 as an index of `table`. Throws a RangeError past its end.
bool readTableIndex(PrJsRealm* realm, PrJsCall* call, PrWasmTable* table, uint32_t* index) {
    double value = 0;
    if (!readAddressValue(realm, prJsCallArg(call, 0), prWasmTableType(table).address, &value))
        return false;
    if (value >= double(prWasmTableSize(table)))
        return rangeError(realm, "the index is past the end of the table");
    *index = uint32_t(value);
    return true;
}

// Table.prototype.get (wasm-js-api-2/#dom-table-get).
bool tableGet(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrWasmTable* table = thisTable(call);
    uint32_t index = 0;
    if (table == nullptr || !readTableIndex(realm, call, table, &index))
        return false;
    PrWasmValueType element = prWasmTableType(table).element;
    if (hiddenFromScript(engineOf(realm), element))
        return hiddenError(realm);
    return prJsCallReturn(call, toJs(realm, element, prWasmTableElement(table, index)));
}

// Table.prototype.set (wasm-js-api-2/#dom-table-set). A missing value is the default, and an undefined one is a value
// to convert, which a funcref table rejects.
bool tableSet(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrWasmTable* table = thisTable(call);
    uint32_t index = 0;
    PrWasmValue value = {};
    if (table == nullptr || !readTableIndex(realm, call, table, &index))
        return false;
    PrWasmValueType element = prWasmTableType(table).element;
    if (hiddenFromScript(engineOf(realm), element))
        return hiddenError(realm);
    bool converted = false;
    if (prJsCallArgCount(call) > 1)
        converted = toWasm(realm, prJsCallArg(call, 1), element, &value);
    else
        converted = defaultValue(realm, element, &value);
    if (!converted)
        return false;
    prWasmTableSetElement(storeOf(realm), table, index, value);
    return true;
}

// Table.prototype.grow (wasm-js-api-2/#dom-table-grow).
bool tableGrow(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrWasmTable* table = thisTable(call);
    double delta = 0;
    PrWasmValue value = {};
    if (table == nullptr || !readAddressValue(realm, prJsCallArg(call, 0), prWasmTableType(table).address, &delta) ||
            !readElement(realm, call, 1, prWasmTableType(table).element, &value))
        return false;
    uint32_t old = 0;
    if (delta > 4294967295.0 || !prWasmTableGrow(storeOf(realm), table, uint32_t(delta), value, &old))
        return rangeError(realm, "the table cannot grow past its maximum");
    return prJsCallReturn(call, addressValue(realm, old, prWasmTableType(table).address));
}

// ---------------------------------------------------------------------------------------------------------------------
// Globals (wasm-js-api-2/#globals)

PrJsValue wrapGlobal(PrJsRealm* realm, PrWasmGlobal* global) {
    return wrapEntity(realm, &kGlobalClass, global, prWasmGlobalEntity(global));
}

bool globalConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "WebAssembly.Global is called without new");
    PrJsValue descriptor = prJsUndefined();
    PrJsValue isMutable = prJsUndefined();
    if (!readDescriptor(realm, call, &descriptor) || !prJsValueProperty(realm, descriptor, "mutable", &isMutable))
        return false;
    PrRawString name = prRawStringNull();
    bool given = false;
    if (!readString(realm, descriptor, "value", &name, &given))
        return false;
    PrWasmGlobalType type = {
        .value = valueTypeFromName(prRawStringView(&name), false),
        .isMutable = prJsValueToBoolean(isMutable),
    };
    prRawStringReset(&name);
    if (!given)
        return typeError(realm, "the descriptor has no value type");
    if (type.value == PrWasmValueType_None)
        return typeError(realm, "the value type is not known");
    // A v128 has no value in script (wasm-js-api-2/#dom-global-global).
    if (type.value == PrWasmValueType_V128)
        return typeError(realm, "a global of v128 cannot be made from script");
    PrWasmValue value = {};
    if (!readElement(realm, call, 1, type.value, &value))
        return false;
    return prJsCallReturn(call, wrapGlobal(realm, prWasmGlobalCreate(storeOf(realm), type, &value)));
}

PrWasmGlobal* PR_NULLABLE thisGlobal(PrJsCall* call) {
    return static_cast<PrWasmGlobal*>(prJsCallThisHandle(call, &kGlobalClass));
}

// Global.prototype.value's getter (wasm-js-api-2/#dom-global-value), and valueOf, which is the same.
bool globalValueGet(void* PR_NULLABLE, PrJsCall* call) {
    PrWasmGlobal* global = thisGlobal(call);
    if (global == nullptr)
        return false;
    PrWasmValueType type = prWasmGlobalType(global).value;
    if (hiddenFromScript(engineOf(prJsCallRealm(call)), type))
        return hiddenError(prJsCallRealm(call));
    PrWasmValue value = {};
    prWasmGlobalValue(global, &value);
    return prJsCallReturn(call, toJs(prJsCallRealm(call), type, value));
}

bool globalValueSet(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrWasmGlobal* global = thisGlobal(call);
    if (global == nullptr)
        return false;
    PrWasmGlobalType type = prWasmGlobalType(global);
    if (!type.isMutable)
        return typeError(realm, "the global is immutable");
    PrWasmValue value = {};
    if (!toWasm(realm, prJsCallArg(call, 0), type.value, &value))
        return false;
    prWasmGlobalSetValue(storeOf(realm), global, &value);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Tags and exceptions (wasm-js-api-2/#tags, wasm-js-api-2/#exceptions)

// Reads the value types of a sequence, which TagType's parameters is.
struct TypeList {
    PrJsRealm* realm;
    RawArray<PrWasmValueType> types;
};

bool readValueType(void* PR_NULLABLE context, PrJsValue item) {
    TypeList* list = static_cast<TypeList*>(context);
    PrStringView name = {};
    if (!prJsValueToString(list->realm, item, &name))
        return false;
    PrWasmValueType type = valueTypeFromName(name, false);
    if (type == PrWasmValueType_None)
        return typeError(list->realm, "the value type is not known");
    list->types.push(type);
    return true;
}

bool tagConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "WebAssembly.Tag is called without new");
    PrJsValue descriptor = prJsUndefined();
    PrJsValue parameters = prJsUndefined();
    if (!readDescriptor(realm, call, &descriptor) || !prJsValueProperty(realm, descriptor, "parameters", &parameters))
        return false;
    if (prJsValueIsUndefined(parameters))
        return typeError(realm, "the descriptor has no parameters");
    TypeList list = {.realm = realm, .types = {}};
    bool ok = prJsValueSequence(realm, parameters, readValueType, &list);
    if (ok) {
        const PrWasmFuncType* type = prWasmFuncTypeIntern(engineOf(realm), list.types.data, list.types.count, nullptr, 0);
        if (type == nullptr) {
            ok = rangeError(realm, "too many types");
        } else {
            PrWasmTag* tag = prWasmTagCreate(storeOf(realm), type);
            ok = prJsCallReturn(call, wrapEntity(realm, &kTagClass, tag, prWasmTagEntity(tag)));
        }
    }
    list.types.reset();
    return ok;
}

PrWasmTag* PR_NULLABLE thisTag(PrJsCall* call) {
    return static_cast<PrWasmTag*>(prJsCallThisHandle(call, &kTagClass));
}

// The name of a value type, as a descriptor names it.
PrStringView valueTypeName(PrWasmValueType type) {
    switch (type) {
        case PrWasmValueType_I32:
            return "i32";
        case PrWasmValueType_I64:
            return "i64";
        case PrWasmValueType_F32:
            return "f32";
        case PrWasmValueType_F64:
            return "f64";
        case PrWasmValueType_FuncRef:
            return "anyfunc";
        case PrWasmValueType_ExternRef:
            return "externref";
        default:
            return "";
    }
}

// Tag.prototype.type, of the type reflection proposal: the tag's parameters by name.
bool tagType(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrWasmTag* tag = thisTag(call);
    if (tag == nullptr)
        return false;
    const PrWasmFuncType* type = prWasmTagType(tag);
    PrJsObject* parameters = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < prWasmFuncTypeParamCount(type); ++i)
        prJsArrayPush(parameters, prJsString(heap, valueTypeName(prWasmFuncTypeParam(type, i))));
    PrJsObject* object = prJsObjectCreateInheriting(heap, prJsRealmObjectPrototype(realm));
    prJsObjectDefine(heap, object, "parameters", prJsObjectValue(parameters), PrJsAttribute_All);
    return prJsCallReturn(call, prJsObjectValue(object));
}

// The Exception object of an exception, the same one while the exception lives, whose slot keeps it.
PrJsObject* wrapException(PrJsRealm* realm, PrWasmObject* exception) {
    if (void* held = prWasmObjectSlot(exception))
        return static_cast<PrJsObject*>(held);
    PrJsObject* wrapper = prJsWrap(realm, &kExceptionClass, exception);
    prWasmObjectSetSlot(exception, wrapper);
    prJsCellWritten(exception);
    return wrapper;
}

// Throws an exception that left the store's code: JSTag's value, as it was thrown into the store, or the exception's
// Exception object.
bool throwException(PrJsRealm* realm, PrWasmObject* exception) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    if (prWasmObjectExceptionTag(exception) == agentOf(realm)->jsTag)
        return prJsThrow(heap, refToJs(realm, prWasmObjectExceptionArg(exception, 0).ref));
    return prJsThrow(heap, prJsObjectValue(wrapException(realm, exception)));
}

// Reads the arguments of an exception of `type`, a sequence of exactly as many values. The payload of an Exception as
// its sequence gives it, before any value converts, which the call's scope keeps.
struct ExceptionPayload {
    PrJsHeap* heap;
    RawArray<PrJsValue> items;
};

bool readExceptionItem(void* PR_NULLABLE context, PrJsValue item) {
    ExceptionPayload* payload = static_cast<ExceptionPayload*>(context);
    prJsScopeKeep(payload->heap, item);
    payload->items.push(item);
    return true;
}

bool exceptionConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsHeap* heap = prJsRealmHeap(realm);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "WebAssembly.Exception is called without new");
    PrWasmTag* tag = static_cast<PrWasmTag*>(prJsValueHandle(prJsCallArg(call, 0), &kTagClass));
    if (tag == nullptr)
        return typeError(realm, "the first argument is not a WebAssembly.Tag");
    // The arguments convert as Web IDL converts them, the payload's whole sequence and then the options, before the tag
    // and the payload are checked and each value converts.
    ExceptionPayload payload = {.heap = heap, .items = {}};
    bool ok = prJsValueSequence(realm, prJsCallArg(call, 1), readExceptionItem, &payload);
    PrJsValue traceStack = prJsUndefined();
    PrJsValue options = prJsCallArg(call, 2);
    if (ok && !prJsValueIsUndefined(options) && !prJsValueIsNull(options)) {
        if (prJsValueObject(options) == nullptr)
            ok = typeError(realm, "the options are not an object");
        else
            ok = prJsValueProperty(realm, options, "traceStack", &traceStack);
    }
    // An exception of JSTag is a value that script throws, never one that script makes.
    const PrWasmFuncType* type = prWasmTagType(tag);
    if (ok && tag == agentOf(realm)->jsTag)
        ok = typeError(realm, "an exception of WebAssembly.JSTag is made by throwing its value");
    if (ok && payload.items.count != prWasmFuncTypeParamCount(type))
        ok = typeError(realm, "the payload's values are not as many as the tag's parameters");
    RawArray<PrWasmValue> values{};
    values.resize(payload.items.count);
    for (uint32_t i = 0; ok && i < payload.items.count; ++i)
        ok = toWasm(realm, payload.items.data[i], prWasmFuncTypeParam(type, i), &values.data[i]);
    payload.items.reset();
    PrWasmObject* exception = nullptr;
    if (ok) {
        exception = prWasmObjectCreateException(storeOf(realm), tag, values.data);
        ok = exception != nullptr || rangeError(realm, "the exception is too large");
    }
    values.reset();
    if (!ok)
        return false;
    PrJsObject* wrapper = wrapException(realm, exception);
    if (prJsValueToBoolean(traceStack)) {
        // The stack is a property of its own, as an error's would read, though an Exception is no error.
        PrJsObject* probe = prJsObjectCreate(heap);
        prJsObjectDefineStack(realm, probe, "");
        prJsObjectDefine(heap, wrapper, "stack", prJsString(heap, prJsObjectStack(heap, probe)), PrJsAttribute_All);
    }
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

PrWasmObject* PR_NULLABLE thisException(PrJsCall* call) {
    return static_cast<PrWasmObject*>(prJsCallThisHandle(call, &kExceptionClass));
}

// Exception.prototype.getArg (wasm-js-api-2/#dom-exception-getarg).
bool exceptionGetArg(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrWasmObject* exception = thisException(call);
    if (exception == nullptr)
        return false;
    PrWasmTag* tag = static_cast<PrWasmTag*>(prJsValueHandle(prJsCallArg(call, 0), &kTagClass));
    if (tag == nullptr)
        return typeError(realm, "the first argument is not a WebAssembly.Tag");
    // An index that names no argument, of any number, is a RangeError.
    double index = 0;
    if (!prJsValueToNumber(realm, prJsCallArg(call, 1), &index))
        return false;
    if (tag != prWasmObjectExceptionTag(exception))
        return typeError(realm, "the exception is not of the tag");
    const PrWasmFuncType* type = prWasmTagType(tag);
    if (!(index >= 0 && index < double(prWasmFuncTypeParamCount(type))) || prF64Trunc(index) != index)
        return rangeError(realm, "the index is past the exception's arguments");
    uint32_t at = uint32_t(index);
    PrWasmValueType argType = prWasmFuncTypeParam(type, at);
    if (hiddenFromScript(engineOf(realm), argType))
        return hiddenError(realm);
    return prJsCallReturn(call, toJs(realm, argType, prWasmObjectExceptionArg(exception, at)));
}

// Exception.prototype.is (wasm-js-api-2/#dom-exception-is).
bool exceptionIs(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrWasmObject* exception = thisException(call);
    if (exception == nullptr)
        return false;
    PrWasmTag* tag = static_cast<PrWasmTag*>(prJsValueHandle(prJsCallArg(call, 0), &kTagClass));
    if (tag == nullptr)
        return typeError(realm, "the argument is not a WebAssembly.Tag");
    return prJsCallReturn(call, prJsBool(tag == prWasmObjectExceptionTag(exception)));
}

// WebAssembly.JSTag (wasm-js-api-2/#dom-webassembly-jstag).
bool jsTagGet(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrWasmTag* tag = agentOf(realm)->jsTag;
    return prJsCallReturn(call, wrapEntity(realm, &kTagClass, tag, prWasmTagEntity(tag)));
}

// ---------------------------------------------------------------------------------------------------------------------
// String builtins (wasm-js-api-2/#builtins-js-string)
//
// Each builtin is a host function whose context is the realm that imported it. A builtin that fails traps
// (wasm-js-api-2/#create-a-builtin-function): it throws a RuntimeError, which no handler of the module catches.

// The string that an externref holds (wasm-js-api-2/#abstract-opdef-unwrapstring). Returns false for any other
// reference, null among them.
bool unwrapString(PrWasmRef ref, PrJsValue* out) {
    if (!prWasmRefIsHost(ref))
        return false;
    *out = hostValueOf(ref);
    return prJsValueIsString(*out);
}

bool builtinTrap(void* PR_NULLABLE realm, PrStringView message) {
    return throwError(static_cast<PrJsRealm*>(realm), ErrorKind_Runtime, message);
}

bool notString(void* PR_NULLABLE realm) {
    return builtinTrap(realm, "the value is not a string");
}

// Makes a builtin's string result, in a scope of its own: the caller's frame holds it once the builtin returns.
template <typename Make>
void stringResult(void* PR_NULLABLE context, PrWasmValue* values, Make make) {
    PrJsHeap* heap = prJsRealmHeap(static_cast<PrJsRealm*>(context));
    uint32_t scope = prJsScopeBegin(heap);
    values[0].ref = hostRefOf(heap, make(heap));
    prJsScopeEnd(heap, scope);
}

// wasm-js-api-2/#js-string-cast
bool stringCast(void* PR_NULLABLE realm, PrWasmFunction*, PrWasmValue* values) {
    PrJsValue string = prJsUndefined();
    return unwrapString(values[0].ref, &string) || notString(realm);
}

// wasm-js-api-2/#js-string-test
bool stringTest(void* PR_NULLABLE, PrWasmFunction*, PrWasmValue* values) {
    PrJsValue string = prJsUndefined();
    values[0].int32 = unwrapString(values[0].ref, &string) ? 1 : 0;
    return true;
}

// wasm-js-api-2/#js-string-fromCharCodeArray: the units of an (array (mut i16)) from `start` to `end`.
bool stringFromCharCodeArray(void* PR_NULLABLE realm, PrWasmFunction*, PrWasmValue* values) {
    PrWasmObject* array = prWasmRefObject(values[0].ref);
    uint32_t start = uint32_t(values[1].int32);
    uint32_t end = uint32_t(values[2].int32);
    if (array == nullptr)
        return builtinTrap(realm, "the array is null");
    if (start > end || end > prWasmArrayLength(array))
        return builtinTrap(realm, "the range is outside the array");
    const uint16_t* units = static_cast<const uint16_t*>(prWasmArrayElements(array)) + start;
    stringResult(realm, values, [&](PrJsHeap* heap) { return prJsStringFromCodeUnits(heap, units, end - start); });
    return true;
}

// wasm-js-api-2/#js-string-intoCharCodeArray: writes a string's units to an (array (mut i16)) from `start`, and returns
// their count.
bool stringIntoCharCodeArray(void* PR_NULLABLE realm, PrWasmFunction*, PrWasmValue* values) {
    PrWasmObject* array = prWasmRefObject(values[1].ref);
    uint32_t start = uint32_t(values[2].int32);
    if (array == nullptr)
        return builtinTrap(realm, "the array is null");
    PrJsValue string = prJsUndefined();
    if (!unwrapString(values[0].ref, &string))
        return notString(realm);
    uint32_t length = prJsStringLength(string);
    if (uint64_t(start) + length > prWasmArrayLength(array))
        return builtinTrap(realm, "the string does not fit in the array");
    prJsStringReadCodeUnits(string, 0, length, static_cast<uint16_t*>(prWasmArrayElements(array)) + start);
    values[0].int32 = int32_t(length);
    return true;
}

// wasm-js-api-2/#js-string-fromCharCode: String.fromCharCode, which takes the low 16 bits.
bool stringFromCharCode(void* PR_NULLABLE realm, PrWasmFunction*, PrWasmValue* values) {
    uint16_t unit = uint16_t(values[0].int32);
    stringResult(realm, values, [&](PrJsHeap* heap) { return prJsStringFromCodeUnits(heap, &unit, 1); });
    return true;
}

// wasm-js-api-2/#js-string-fromCodePoint
bool stringFromCodePoint(void* PR_NULLABLE realm, PrWasmFunction*, PrWasmValue* values) {
    uint32_t codePoint = uint32_t(values[0].int32);
    if (codePoint > 0x10ffff)
        return builtinTrap(realm, "the value is not a code point");
    uint16_t units[2] = {uint16_t(codePoint), 0};
    uint32_t count = 1;
    if (codePoint >= 0x10000) {
        units[0] = uint16_t(0xd800 + ((codePoint - 0x10000) >> 10));
        units[1] = uint16_t(0xdc00 + (codePoint & 0x3ff));
        count = 2;
    }
    stringResult(realm, values, [&](PrJsHeap* heap) { return prJsStringFromCodeUnits(heap, units, count); });
    return true;
}

// wasm-js-api-2/#js-string-charCodeAt
bool stringCharCodeAt(void* PR_NULLABLE realm, PrWasmFunction*, PrWasmValue* values) {
    uint32_t index = uint32_t(values[1].int32);
    PrJsValue string = prJsUndefined();
    if (!unwrapString(values[0].ref, &string))
        return notString(realm);
    if (index >= prJsStringLength(string))
        return builtinTrap(realm, "the index is past the string");
    values[0].int32 = prJsStringCodeUnit(string, index);
    return true;
}

// wasm-js-api-2/#js-string-codePointAt
bool stringCodePointAt(void* PR_NULLABLE realm, PrWasmFunction*, PrWasmValue* values) {
    uint32_t index = uint32_t(values[1].int32);
    PrJsValue string = prJsUndefined();
    if (!unwrapString(values[0].ref, &string))
        return notString(realm);
    if (index >= prJsStringLength(string))
        return builtinTrap(realm, "the index is past the string");
    values[0].int32 = int32_t(prJsStringCodePoint(string, index));
    return true;
}

// wasm-js-api-2/#js-string-length
bool stringLength(void* PR_NULLABLE realm, PrWasmFunction*, PrWasmValue* values) {
    PrJsValue string = prJsUndefined();
    if (!unwrapString(values[0].ref, &string))
        return notString(realm);
    values[0].int32 = int32_t(prJsStringLength(string));
    return true;
}

// wasm-js-api-2/#js-string-concat
bool stringConcat(void* PR_NULLABLE realm, PrWasmFunction*, PrWasmValue* values) {
    PrJsValue first = prJsUndefined();
    PrJsValue second = prJsUndefined();
    if (!unwrapString(values[0].ref, &first) || !unwrapString(values[1].ref, &second))
        return notString(realm);
    // A string past the longest throws a RangeError.
    PrJsRealm* jsRealm = static_cast<PrJsRealm*>(realm);
    PrJsHeap* heap = prJsRealmHeap(jsRealm);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsValue joined = prJsUndefined();
    bool ok = prJsStringConcat(jsRealm, first, second, &joined);
    if (ok)
        values[0].ref = hostRefOf(heap, joined);
    prJsScopeEnd(heap, scope);
    return ok;
}

// wasm-js-api-2/#js-string-substring: the units from `start` to `end`, which the string's length bounds, or the empty
// string where `start` is past either.
bool stringSubstring(void* PR_NULLABLE realm, PrWasmFunction*, PrWasmValue* values) {
    uint32_t start = uint32_t(values[1].int32);
    uint32_t end = uint32_t(values[2].int32);
    PrJsValue string = prJsUndefined();
    if (!unwrapString(values[0].ref, &string))
        return notString(realm);
    uint32_t length = prJsStringLength(string);
    if (start > end || start > length)
        start = end = 0;
    if (end > length)
        end = length;
    stringResult(realm, values, [&](PrJsHeap* heap) { return prJsStringSlice(heap, string, start, end); });
    return true;
}

// wasm-js-api-2/#js-string-equals: either may be null, which equals only null.
bool stringEquals(void* PR_NULLABLE realm, PrWasmFunction*, PrWasmValue* values) {
    PrJsValue first = prJsNull();
    PrJsValue second = prJsNull();
    if ((values[0].ref != 0 && !unwrapString(values[0].ref, &first)) ||
            (values[1].ref != 0 && !unwrapString(values[1].ref, &second)))
        return notString(realm);
    bool nulls = prJsValueIsNull(first) || prJsValueIsNull(second);
    bool equal = nulls ? prJsValueIsNull(first) && prJsValueIsNull(second) : prJsStringEquals(first, second);
    values[0].int32 = equal ? 1 : 0;
    return true;
}

// wasm-js-api-2/#js-string-compare: -1, 0 or 1, by the strings' code units.
bool stringCompare(void* PR_NULLABLE realm, PrWasmFunction*, PrWasmValue* values) {
    PrJsValue first = prJsUndefined();
    PrJsValue second = prJsUndefined();
    if (!unwrapString(values[0].ref, &first) || !unwrapString(values[1].ref, &second))
        return notString(realm);
    int32_t order = prJsStringCompare(first, second);
    values[0].int32 = order < 0 ? -1 : order > 0 ? 1 : 0;
    return true;
}

// A builtin's parameter that is (ref null (array (mut i16))), whose type the engine makes (prWasmArrayTypeIntern).
constexpr PrWasmValueType kCharCodeArray = 1;

// A builtin of the js-string set: its name, its function, and its type, of one result.
struct StringBuiltin {
    PrStringView name;
    PrWasmHostFn fn;
    uint32_t paramCount;
    PrWasmValueType params[3];
    PrWasmValueType result;
};

constexpr PrWasmValueType kExternRef = PrWasmValueType_ExternRef;
constexpr PrWasmValueType kI32 = PrWasmValueType_I32;

constexpr StringBuiltin kStringBuiltins[] = {
    {"cast", stringCast, 1, {kExternRef}, kStringType},
    {"test", stringTest, 1, {kExternRef}, kI32},
    {"fromCharCodeArray", stringFromCharCodeArray, 3, {kCharCodeArray, kI32, kI32}, kStringType},
    {"intoCharCodeArray", stringIntoCharCodeArray, 3, {kExternRef, kCharCodeArray, kI32}, kI32},
    {"fromCharCode", stringFromCharCode, 1, {kI32}, kStringType},
    {"fromCodePoint", stringFromCodePoint, 1, {kI32}, kStringType},
    {"charCodeAt", stringCharCodeAt, 2, {kExternRef, kI32}, kI32},
    {"codePointAt", stringCodePointAt, 2, {kExternRef, kI32}, kI32},
    {"length", stringLength, 1, {kExternRef}, kI32},
    {"concat", stringConcat, 2, {kExternRef, kExternRef}, kStringType},
    {"substring", stringSubstring, 3, {kExternRef, kI32, kI32}, kStringType},
    {"equals", stringEquals, 2, {kExternRef, kExternRef}, kI32},
    {"compare", stringCompare, 2, {kExternRef, kExternRef}, kI32},
};
PR_STATIC_ASSERT(countOf(kStringBuiltins) == kStringBuiltinCount);

// The builtin that an import names (wasm-js-api-2/#find-a-builtin), by its index in kStringBuiltins, or
// kStringBuiltinCount for an import of none: one of the module wasm:js-string, if the options enable the set.
uint32_t findStringBuiltin(const CompileOptions& options, PrWasmImport imported) {
    if (options.builtins != BuiltinSets_Strings || imported.module != "wasm:js-string")
        return kStringBuiltinCount;
    for (uint32_t i = 0; i < kStringBuiltinCount; ++i) {
        if (imported.name == kStringBuiltins[i].name)
            return i;
    }
    return kStringBuiltinCount;
}

// The type of a builtin, of the agent's engine: a final type of its own recursive group, as is the array type that two
// of them take. Null if the engine has no room for it, which no module's import then has, as each of a module's types
// is the engine's.
const PrWasmFuncType* PR_NULLABLE stringBuiltinType(WasmAgent* agent, uint32_t index) {
    if (agent->stringTypes[index] != nullptr)
        return agent->stringTypes[index];
    const StringBuiltin& builtin = kStringBuiltins[index];
    PrWasmEngine* engine = prWasmStoreEngine(agent->store);
    PrWasmValueType params[countOf(kStringBuiltins[0].params)] = {};
    for (uint32_t i = 0; i < builtin.paramCount; ++i) {
        params[i] = builtin.params[i];
        if (params[i] == kCharCodeArray) {
            PrWasmHeapType array = prWasmArrayTypeIntern(engine, PrWasmStorageType_I16, true);
            if (array == 0)
                return nullptr;
            params[i] = prWasmRefType(array, true);
        }
    }
    agent->stringTypes[index] = prWasmFuncTypeIntern(engine, params, builtin.paramCount, &builtin.result, 1);
    return agent->stringTypes[index];
}

// The function of a builtin that the realm imports (wasm-js-api-2/#instantiate-a-builtin-set), the same for each
// import.
PrWasmFunction* stringBuiltin(PrJsRealm* realm, uint32_t index) {
    WasmRealm* wasm = realmOf(realm);
    if (wasm->strings[index] == nullptr) {
        // The module's import of the builtin matched its type, which the engine then has (validateBuiltins).
        const PrWasmFuncType* type = stringBuiltinType(agentOf(realm), index);
        PR_ASSERT(type != nullptr);
        // The function's cell keeps the realm that it runs in, and the realm keeps the function (traceRealm).
        wasm->strings[index] = prWasmFunctionCreateHost(storeOf(realm), type, 0, kStringBuiltins[index].fn, realm);
        EntityCell* cell = cellOf(prWasmFunctionEntity(wasm->strings[index]));
        cell->realm = realm;
        prJsCellWritten(cell);
    }
    return wasm->strings[index];
}

// ---------------------------------------------------------------------------------------------------------------------
// Instances (wasm-js-api-2/#instances)

// Resolves an import that is a function: an exported function is itself, and any other callable becomes a host function
// that calls it, whose index, which names its exported function, is `index`: the number of functions that the imports
// before it resolved to (wasm-js-api-2/#read-the-imports).
bool readFunctionImport(PrJsRealm* realm, PrJsRealm* incumbent, PrWasmImport imported, PrJsValue value, uint32_t index,
        PrWasmExtern* out) {
    const Suspending* suspending = static_cast<const Suspending*>(prJsValueHandle(value, &kSuspendingClass));
    if (suspending != nullptr) {
        value = suspending->function;
    } else if (!prJsValueIsCallable(value)) {
        return throwError(realm, ErrorKind_Link, "an imported function is not callable");
    } else if (PrWasmFunction* function = exportedFunction(value)) {
        out->function = function;
        return true;
    }
    // The host function's cell owns the import, and keeps its function and the realm that imported it, whose script the
    // calls run in.
    WasmAgent* agent = agentOf(realm);
    HostImport* host = allocZeroed<HostImport>();
    host->function = value;
    host->realm = realm;
    host->incumbent = incumbent;
    host->suspending = suspending != nullptr;
    out->function = prWasmFunctionCreateHost(agent->store, imported.type.function, index, callHost, host);
    host->type = prWasmFunctionType(out->function);
    host->host = out->function;
    EntityCell* cell = cellOf(prWasmFunctionEntity(out->function));
    cell->host = host;
    prJsCellWritten(cell);
    return true;
}

// Resolves an import that is a global: a Global is itself, and a number or a reference that matches an immutable
// global's type becomes a new global of that value.
bool readGlobalImport(PrJsRealm* realm, PrWasmImport imported, PrJsValue value, PrWasmExtern* out) {
    if (PrWasmGlobal* global = static_cast<PrWasmGlobal*>(prJsValueHandle(value, &kGlobalClass))) {
        out->global = global;
        return true;
    }
    // A value that is no Global makes an immutable one of the import's type (wasm-js-api-2/#read-the-imports): an i64's
    // value is a BigInt, an i32's, an f32's or an f64's a Number, and a reference's any value that converts to it.
    PrWasmGlobalType type = imported.type.global;
    PrWasmValueType valueType = type.value;
    bool numeric = valueType == PrWasmValueType_I32 || valueType == PrWasmValueType_F32 ||
        valueType == PrWasmValueType_F64;
    if ((valueType == PrWasmValueType_I64 && !prJsValueIsBigInt(value)) || (numeric && !prJsValueIsNumber(value)) ||
            valueType == PrWasmValueType_V128)
        return throwError(realm, ErrorKind_Link, "an imported global's value does not match its type");
    if (type.isMutable)
        return throwError(realm, ErrorKind_Link, "an imported mutable global is not a WebAssembly.Global");
    PrWasmValue initial = {};
    if (!toWasm(realm, value, valueType, &initial)) {
        if (prJsExceptionTerminates(prJsRealmHeap(realm)))
            return false;
        prJsExceptionTake(prJsRealmHeap(realm));
        return throwError(realm, ErrorKind_Link, "an imported global's value does not convert to its type");
    }
    out->global = prWasmGlobalCreate(storeOf(realm), type, &initial);
    return true;
}

// Read the imports (wasm-js-api-2/#read-the-imports): resolves each import of `module` in `imports` into `externs`. A
// string constant is the import's name, and a builtin is its function, which the module's options enable. Returns
// false, with a TypeError or a LinkError pending, if an import is missing or of the wrong kind.
bool readImports(PrJsRealm* realm, PrJsRealm* incumbent, const PrWasmModule* module, const CompileOptions& options,
        PrJsValue imports, RawArray<PrWasmExtern>* externs) {
    uint32_t count = prWasmModuleImportCount(module);
    if (count != 0 && prJsValueObject(imports) == nullptr)
        return typeError(realm, "the module has imports, and the import object is not an object");
    uint32_t functions = 0;
    for (uint32_t i = 0; i < count; ++i) {
        PrWasmImport imported = prWasmModuleImport(module, i);
        if (isStringConstant(options, imported)) {
            PrWasmExtern resolved = {.kind = PrWasmExternKind_Global};
            PrJsValue constant = prJsString(prJsRealmHeap(realm), imported.name);
            if (!readGlobalImport(realm, imported, constant, &resolved))
                return false;
            externs->push(resolved);
            continue;
        }
        uint32_t builtin = findStringBuiltin(options, imported);
        if (builtin != kStringBuiltinCount) {
            externs->push({.kind = PrWasmExternKind_Function, .function = stringBuiltin(realm, builtin)});
            ++functions;
            continue;
        }
        PrJsValue object = prJsUndefined();
        if (!prJsValueProperty(realm, imports, imported.module, &object))
            return false;
        if (prJsValueObject(object) == nullptr)
            return typeError(realm, "an import's module is not an object");
        PrJsValue value = prJsUndefined();
        if (!prJsValueProperty(realm, object, imported.name, &value))
            return false;
        PrWasmExtern resolved = {.kind = imported.type.kind};
        bool ok = true;
        switch (imported.type.kind) {
            case PrWasmExternKind_Function:
                ok = readFunctionImport(realm, incumbent, imported, value, functions++, &resolved);
                break;
            case PrWasmExternKind_Global:
                ok = readGlobalImport(realm, imported, value, &resolved);
                break;
            case PrWasmExternKind_Memory:
                resolved.memory = static_cast<PrWasmMemory*>(prJsValueHandle(value, &kMemoryClass));
                ok = resolved.memory != nullptr ||
                    throwError(realm, ErrorKind_Link, "an imported memory is not a WebAssembly.Memory");
                break;
            case PrWasmExternKind_Table:
                resolved.table = static_cast<PrWasmTable*>(prJsValueHandle(value, &kTableClass));
                ok = resolved.table != nullptr ||
                    throwError(realm, ErrorKind_Link, "an imported table is not a WebAssembly.Table");
                break;
            case PrWasmExternKind_Tag:
                resolved.tag = static_cast<PrWasmTag*>(prJsValueHandle(value, &kTagClass));
                ok = resolved.tag != nullptr ||
                    throwError(realm, ErrorKind_Link, "an imported tag is not a WebAssembly.Tag");
                break;
            default:
                ok = throwError(realm, ErrorKind_Link, "the import's kind is not supported");
                break;
        }
        if (!ok)
            return false;
        externs->push(resolved);
    }
    return true;
}

// Create an exports object (wasm-js-api-2/#create-an-exports-object): a frozen object without a prototype, with a
// property for each export.
PrJsObject* exportsObject(PrJsRealm* realm, PrWasmInstance* instance) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    const PrWasmModule* module = prWasmInstanceModule(instance);
    PrJsObject* exports = prJsObjectCreate(heap);
    for (uint32_t i = 0; i < prWasmModuleExportCount(module); ++i) {
        PrWasmExtern value = prWasmInstanceExport(instance, i);
        PrJsValue item = prJsUndefined();
        switch (value.kind) {
            case PrWasmExternKind_Function:
                item = wrapFunction(realm, value.function);
                break;
            case PrWasmExternKind_Table:
                item = wrapTable(realm, value.table);
                break;
            case PrWasmExternKind_Memory:
                item = wrapMemory(realm, value.memory);
                break;
            case PrWasmExternKind_Global:
                item = wrapGlobal(realm, value.global);
                break;
            case PrWasmExternKind_Tag:
                item = wrapEntity(realm, &kTagClass, value.tag, prWasmTagEntity(value.tag));
                break;
            default:
                break;
        }
        prJsObjectDefine(heap, exports, prWasmModuleExport(module, i).name, item, PrJsAttribute_All);
    }
    prJsObjectFreeze(realm, exports);
    return exports;
}

// Instantiates a Module object with `imports`, and writes its Instance object. The entity of an import, which an
// instance of it keeps.
PrWasmEntity* PR_NULLABLE externEntity(const PrWasmExtern& value) {
    switch (value.kind) {
        case PrWasmExternKind_Function:
            return prWasmFunctionEntity(value.function);
        case PrWasmExternKind_Table:
            return prWasmTableEntity(value.table);
        case PrWasmExternKind_Memory:
            return prWasmMemoryEntity(value.memory);
        case PrWasmExternKind_Global:
            return prWasmGlobalEntity(value.global);
        case PrWasmExternKind_Tag:
            return prWasmTagEntity(value.tag);
        default:
            return nullptr;
    }
}

// The imports that WebAssembly.instantiate read of a Module, which wait for the job that instantiates it
// (wasm-js-api-2/#asynchronously-instantiate-a-webassembly-module): an internal object, whose wrapper keeps their
// entities.
struct ReadImports {
    RawArray<PrWasmExtern> externs;
};

void readImportsRelease(void* handle) {
    static_cast<ReadImports*>(handle)->externs.reset();
    prMemoryFree(handle);
}

void readImportsTrace(void* handle, PrJsTracer* tracer) {
    const ReadImports* read = static_cast<const ReadImports*>(handle);
    for (uint32_t i = 0; i < read->externs.count; ++i)
        prJsTracerVisitCell(tracer, cellOf(externEntity(read->externs.data[i])));
}

constexpr PrJsHostClass kReadImportsClass = {
    .name = "WebAssembly imports",
    .releaseFn = readImportsRelease,
    .traceFn = readImportsTrace,
};

// Instantiates a module object with the imports that were read of it.
bool instantiateWith(PrJsRealm* realm, PrJsValue moduleObject, const RawArray<PrWasmExtern>& externs, PrJsValue* out) {
    const PrWasmModule* module = moduleOf(moduleObject);
    PrWasmInstance* instance = nullptr;
    PrWasmInstantiateError error = {};
    PrStatus status = prWasmInstanceCreate(storeOf(realm), module, externs.data, externs.count, &instance, &error);
    if (status == PrStatus_NotAllowed)
        return throwError(realm, ErrorKind_Link, "an import does not match its type");
    if (status == PrStatus_Limit)
        return rangeError(realm, "a table or a memory could not be allocated");
    if (status != PrStatus_Ok)
        return throwTrap(realm, error.trap);
    PrJsValue wrapper = wrapEntity(realm, &kInstanceClass, instance, prWasmInstanceEntity(instance));
    prJsWrapperSetInternal(prJsValueObject(wrapper), kInternalExports, prJsObjectValue(exportsObject(realm, instance)));
    *out = wrapper;
    return true;
}

// Reads the imports of a module object from `imports`, for a call whose incumbent realm is `incumbent`, and
// instantiates it with them.
bool instantiate(PrJsRealm* realm, PrJsRealm* incumbent, PrJsValue moduleObject, PrJsValue imports, PrJsValue* out) {
    RawArray<PrWasmExtern> externs{};
    bool ok = readImports(realm, incumbent, moduleOf(moduleObject), moduleOptions(moduleObject), imports, &externs) &&
        instantiateWith(realm, moduleObject, externs, out);
    externs.reset();
    return ok;
}

bool instanceConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "WebAssembly.Instance is called without new");
    const PrWasmModule* module = nullptr;
    PrJsValue imports = prJsCallArg(call, 1);
    if (!readModule(realm, prJsCallArg(call, 0), &module))
        return false;
    if (!prJsValueIsUndefined(imports) && prJsValueObject(imports) == nullptr)
        return typeError(realm, "the import object is not an object");
    PrJsValue instance = prJsUndefined();
    return instantiate(realm, prJsCallIncumbentRealm(call), prJsCallArg(call, 0), imports, &instance) &&
        prJsCallReturn(call, instance);
}

// Instance.prototype.exports (wasm-js-api-2/#dom-instance-exports).
bool instanceExports(void* PR_NULLABLE, PrJsCall* call) {
    if (prJsCallThisHandle(call, &kInstanceClass) == nullptr)
        return false;
    return prJsCallReturn(call, prJsWrapperInternal(prJsCallThisWrapper(call), kInternalExports));
}

// ---------------------------------------------------------------------------------------------------------------------
// JavaScript Promise Integration (wasm-js-api-2-fork-js-promise-integration/#jspi)
//
// A promising function runs an exported function's call as one that may suspend. A suspending import that the call
// reaches through the store's code alone suspends it on the promise of what its script function returned; the call's
// frames wait apart from the stack in a suspension, which a SuspendedCall's wrapper keeps, and the promise's reactions
// resume it with the promise's value, or throw its reason into it. The promising function's promise settles once the
// call ends.

// WebAssembly.Suspending (wasm-js-api-2-fork-js-promise-integration/#dom-suspending-suspending).
bool suspendingConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "WebAssembly.Suspending is called without new");
    PrJsValue function = prJsCallArg(call, 0);
    if (!prJsValueIsCallable(function))
        return typeError(realm, "the argument is not callable");
    Suspending* suspending = allocZeroed<Suspending>();
    suspending->function = function;
    return prJsCallReturn(call, prJsObjectValue(prJsWrap(realm, &kSuspendingClass, suspending)));
}

// Settles a promising function's promise with how its call ended
// (wasm-js-api-2-fork-js-promise-integration/#evaluate-a-promising-function): with its results, or rejected with its
// exception or its trap's error, or, for a call that suspended, once the promise that suspended it settles and the call
// resumes.
void settlePromising(PrJsRealm* realm, PrJsObject* promise, const ExportedFunction* exported, PrWasmTrap trap,
    const PrWasmValue* values, PrWasmSuspension* PR_NULLABLE suspension);

// A promising function's call that its promise's reaction resumes: with the value, or the reason, that the promise that
// suspended it settled with.
bool resumeCall(PrJsCall* call, bool fulfilled) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsObject* wrapper = prJsValueObject(prJsCallHeld(call));
    SuspendedCall* suspended = static_cast<SuspendedCall*>(prJsValueHandle(prJsCallHeld(call), &kSuspendedCallClass));
    PR_ASSERT(suspended != nullptr && suspended->suspension != nullptr);
    // The call keeps its suspension, which its trace reports the frames of, until the resume consumes it: converting
    // the results runs script, and an exception allocates.
    PrWasmSuspension* suspension = suspended->suspension;
    PrJsObject* promise = prJsValueObject(prJsWrapperInternal(wrapper, kInternalPromise));
    const ExportedFunction* exported = suspended->exported;
    const HostImport* host = suspended->host;

    // The host function's results, or the exception that it throws, of the value or the reason.
    uint32_t width = prWasmFuncTypeWidth(host->type);
    PrWasmValue* results = static_cast<PrWasmValue*>(prMemoryAlloc((width + 1) * sizeof(PrWasmValue)));
    PrWasmObject* exception = nullptr;
    PrJsValue settled = prJsCallArg(call, 0);
    bool converted = fulfilled && hostResults(realm, host->type, settled, results);
    if (!fulfilled)
        prJsThrow(prJsRealmHeap(realm), settled);
    if (!converted) {
        exception = storeException(realm);
        if (exception == nullptr) {
            // An interrupt ends the call where it waits.
            suspended->suspension = nullptr;
            prWasmSuspensionAbandon(exported->store, suspension);
            prMemoryFree(results);
            return false;
        }
    }
    CallValues values;
    values.init(exported);
    PrWasmSuspension* next = nullptr;
    suspended->suspension = nullptr;
    PrWasmTrap trap = prWasmSuspensionResume(exported->store, suspension, results, exception, values.data, &next);
    prMemoryFree(results);
    settlePromising(realm, promise, exported, trap, values.data, next);
    values.reset();
    return true;
}

bool resumeFulfilled(void* PR_NULLABLE, PrJsCall* call) {
    return resumeCall(call, true);
}

bool resumeRejected(void* PR_NULLABLE, PrJsCall* call) {
    return resumeCall(call, false);
}

void settlePromising(PrJsRealm* realm, PrJsObject* promise, const ExportedFunction* exported, PrWasmTrap trap,
        const PrWasmValue* values, PrWasmSuspension* PR_NULLABLE suspension) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    if (trap == PrWasmTrap_None) {
        prJsPromiseResolve(realm, promise, resultsToJs(realm, exported, values));
        return;
    }
    if (trap != PrWasmTrap_Suspended) {
        throwTrap(realm, trap);
        if (!prJsExceptionTerminates(heap))
            prJsPromiseReject(realm, promise, prJsExceptionTake(heap));
        return;
    }
    // Await the promise that the suspending import returned
    // (wasm-js-api-2-fork-js-promise-integration/#create-a-suspending-function).
    WasmAgent* agent = agentOf(realm);
    PR_ASSERT(suspension != nullptr && agent->awaited != nullptr && agent->awaiting != nullptr);
    PrJsValue awaited = prJsRootValue(agent->awaited);
    prJsRootDestroy(agent->awaited);
    agent->awaited = nullptr;
    SuspendedCall* suspended = allocZeroed<SuspendedCall>();
    *suspended = {
        .suspension = suspension,
        .exported = exported,
        .host = agent->awaiting,
        .agent = agent,
        .index = agent->suspended.count,
    };
    agent->awaiting = nullptr;
    agent->suspended.push(suspended);
    PrJsObject* wrapper = prJsWrap(realm, &kSuspendedCallClass, suspended);
    prJsWrapperSetInternal(wrapper, kInternalPromise, prJsObjectValue(promise));
    PrJsValue held = prJsObjectValue(wrapper);
    PrJsObject* fulfilled = prJsObjectCreateFunctionHolding(realm, "", 1, resumeFulfilled, nullptr, held);
    PrJsObject* rejected = prJsObjectCreateFunctionHolding(realm, "", 1, resumeRejected, nullptr, held);
    prJsPromiseThen(realm, prJsValueObject(awaited), prJsObjectValue(fulfilled), prJsObjectValue(rejected));
}

// Run a promising function (wasm-js-api-2-fork-js-promise-integration/#run-a-promising-function): calls the exported
// function that the promising function holds as a call that may suspend, and returns the promise of its results. An
// argument that does not convert rejects the promise, as an async function's would.
bool runPromising(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsHeap* heap = prJsRealmHeap(realm);
    const ExportedFunction* exported = exportedRecord(prJsCallHeld(call));
    PrJsObject* promise = prJsObjectCreatePromise(realm);
    CallValues values;
    values.init(exported);
    if (readArguments(call, exported, values.data)) {
        PrWasmSuspension* suspension = nullptr;
        PrWasmTrap trap = prWasmFunctionCallSuspendable(exported->store, exported->function, values.data, &suspension);
        settlePromising(realm, promise, exported, trap, values.data, suspension);
    } else if (!prJsExceptionTerminates(heap)) {
        prJsPromiseReject(realm, promise, prJsExceptionTake(heap));
    }
    values.reset();
    if (prJsExceptionTerminates(heap))
        return false;
    return prJsCallReturn(call, prJsObjectValue(promise));
}

// WebAssembly.promising (wasm-js-api-2-fork-js-promise-integration/#dom-webassembly-promising).
bool promising(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue function = prJsCallArg(call, 0);
    if (!prJsValueIsCallable(function))
        return typeError(realm, "the argument is not callable");
    if (exportedRecord(function) == nullptr)
        return typeError(realm, "the argument is not an exported function");
    PrJsObject* wrapper = prJsObjectCreateFunctionHolding(realm, "", 1, runPromising, nullptr, function);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

// ---------------------------------------------------------------------------------------------------------------------
// The namespace (wasm-js-api-2/#webassembly-namespace)

// WebAssembly.validate (wasm-js-api-2/#dom-webassembly-validate).
bool validate(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    CompileOptions options = {};
    PrByteView bytes = {};
    if (!readCompileArguments(realm, prJsCallArg(call, 0), prJsCallArg(call, 1), &options) ||
            !readBytes(realm, prJsCallArg(call, 0), &bytes))
        return false;
    const PrWasmModule* module = nullptr;
    bool valid = prWasmModuleCreate(engineOf(realm), bytes, &module, nullptr) == PrStatus_Ok &&
        validateOptions(realm, module, options);
    prWasmModuleRelease(module);
    return prJsCallReturn(call, prJsBool(valid));
}

// Settles a new promise as a call's outcome: resolved with `value` if `ok`, and otherwise rejected with the pending
// exception. A termination stays pending and stops the call, with no promise, as it stops script.
bool settle(PrJsCall* call, bool ok, PrJsValue value) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsHeap* heap = prJsRealmHeap(realm);
    if (!ok && prJsExceptionTerminates(heap))
        return false;
    PrJsObject* promise = prJsObjectCreatePromise(realm);
    if (ok)
        prJsPromiseResolve(realm, promise, value);
    else
        prJsPromiseReject(realm, promise, prJsExceptionTake(heap));
    return prJsCallReturn(call, prJsObjectValue(promise));
}

// The result object of instantiate, {module, instance}.
PrJsValue instantiateResult(PrJsRealm* realm, PrJsValue module, PrJsValue instance) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsObject* object = prJsObjectCreateInheriting(heap, prJsRealmObjectPrototype(realm));
    prJsObjectDefine(heap, object, "module", module, PrJsAttribute_All);
    prJsObjectDefine(heap, object, "instance", instance, PrJsAttribute_All);
    return prJsObjectValue(object);
}

// WebAssembly.compile (wasm-js-api-2/#dom-webassembly-compile).
bool compileMethod(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    CompileOptions options = {};
    if (!readCompileArguments(realm, prJsCallArg(call, 0), prJsCallArg(call, 1), &options))
        return settle(call, false, prJsUndefined());
    const PrWasmModule* module = compile(realm, prJsCallArg(call, 0), options);
    return settle(call, module != nullptr, module != nullptr ? wrapModule(realm, module, options) : prJsUndefined());
}

// The job that instantiates a compiled module (wasm-js-api-2/#asynchronously-instantiate-a-webassembly-module), which
// holds [module object, import object, promise, whether the promise takes {module, instance}]: the imports that were
// read already (ReadImports), or the import object to read them of.
bool instantiateJob(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue held = prJsCallHeld(call);
    PrJsValue items[4] = {};
    for (uint32_t i = 0; i < 4; ++i)
        prJsValueIndex(realm, held, i, &items[i]);
    PrJsObject* promise = prJsValueObject(items[2]);
    PrJsValue instance = prJsUndefined();
    const ReadImports* read = static_cast<const ReadImports*>(prJsValueHandle(items[1], &kReadImportsClass));
    bool ok = false;
    if (read != nullptr)
        ok = instantiateWith(realm, items[0], read->externs, &instance);
    else
        ok = instantiate(realm, prJsCallIncumbentRealm(call), items[0], items[1], &instance);
    if (!ok) {
        // A termination leaves the promise as it is, and stops the job, as it stops script.
        if (prJsExceptionTerminates(prJsRealmHeap(realm)))
            return false;
        prJsPromiseReject(realm, promise, prJsExceptionTake(prJsRealmHeap(realm)));
        return true;
    }
    prJsPromiseResolve(realm, promise, prJsValueBool(items[3]) ? instantiateResult(realm, items[0], instance) : instance);
    return true;
}

// Instantiates a module object with `imports` in a later job, and returns the promise of the outcome: the instance, or
// {module, instance} if `pair`.
PrJsValue instantiateLater(PrJsRealm* realm, PrJsValue module, PrJsValue imports, bool pair) {
    PrJsObject* promise = prJsObjectCreatePromise(realm);
    PrJsObject* held = prJsObjectCreateArray(realm);
    prJsArrayPush(held, module);
    prJsArrayPush(held, imports);
    prJsArrayPush(held, prJsObjectValue(promise));
    prJsArrayPush(held, prJsBool(pair));
    PrJsObject* job = prJsObjectCreateFunctionHolding(realm, "", 0, instantiateJob, nullptr, prJsObjectValue(held));
    prJsRealmEnqueueCall(realm, prJsObjectValue(job));
    return prJsObjectValue(promise);
}

// WebAssembly.instantiate (wasm-js-api-2/#dom-webassembly-instantiate and
// wasm-js-api-2/#dom-webassembly-instantiate-moduleobject-importobject): of a Module, the Instance; of bytes, the
// module that they compile to with the options and its instance, once the module has compiled.
bool instantiateMethod(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue source = prJsCallArg(call, 0);
    PrJsValue imports = prJsCallArg(call, 1);
    if (!prJsValueIsUndefined(imports) && prJsValueObject(imports) == nullptr)
        return settle(call, typeError(realm, "the import object is not an object"), prJsUndefined());
    // A Module's imports are read at once, and the module is instantiated later with them.
    if (moduleOf(source) != nullptr) {
        ReadImports* read = allocZeroed<ReadImports>();
        if (!readImports(realm, prJsCallIncumbentRealm(call), moduleOf(source), moduleOptions(source), imports,
                &read->externs)) {
            readImportsRelease(read);
            return settle(call, false, prJsUndefined());
        }
        PrJsObject* held = prJsWrap(realm, &kReadImportsClass, read);
        return prJsCallReturn(call, instantiateLater(realm, source, prJsObjectValue(held), false));
    }
    CompileOptions options = {};
    if (!readCompileArguments(realm, source, prJsCallArg(call, 2), &options))
        return settle(call, false, prJsUndefined());
    const PrWasmModule* module = compile(realm, source, options);
    if (module == nullptr)
        return settle(call, false, prJsUndefined());
    return prJsCallReturn(call, instantiateLater(realm, wrapModule(realm, module, options), imports, true));
}

// Calls `object`'s method `name` with `argument`, as a promise's then is called.
bool invoke(PrJsRealm* realm, PrJsValue object, PrStringView name, PrJsValue argument, PrJsValue* out) {
    PrJsValue method = prJsUndefined();
    return prJsValueProperty(realm, object, name, &method) && prJsCall(realm, method, object, &argument, 1, out);
}

// What streaming holds until the bytes arrive: the import object, and the options that the bytes compile with, as
// [imports, builtins, constants].
PrJsValue holdStreaming(PrJsRealm* realm, PrJsValue imports, const CompileOptions& options) {
    PrJsObject* held = prJsObjectCreateArray(realm);
    prJsArrayPush(held, imports);
    prJsArrayPush(held, prJsNumber(options.builtins));
    prJsArrayPush(held, options.constants);
    return prJsObjectValue(held);
}

CompileOptions heldOptions(PrJsRealm* realm, PrJsValue held, PrJsValue* imports) {
    PrJsValue builtins = prJsUndefined();
    CompileOptions options = {.builtins = BuiltinSets_None, .constants = prJsNull()};
    prJsValueIndex(realm, held, 0, imports);
    prJsValueIndex(realm, held, 1, &builtins);
    prJsValueIndex(realm, held, 2, &options.constants);
    options.builtins = BuiltinSets(prJsValueNumber(builtins));
    return options;
}

// The bytes of a response that compileStreaming waits for (wasm-web-api-2/#compile-a-potential-webassembly-response),
// which compile to its module.
bool streamedModule(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue imports = prJsUndefined();
    CompileOptions options = heldOptions(realm, prJsCallHeld(call), &imports);
    const PrWasmModule* module = compile(realm, prJsCallArg(call, 0), options);
    return module != nullptr && prJsCallReturn(call, wrapModule(realm, module, options));
}

// The bytes of a response that instantiateStreaming waits for, which compile to a module that is then instantiated with
// the import object that the function holds, as {module, instance}.
bool streamedInstance(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue imports = prJsUndefined();
    CompileOptions options = heldOptions(realm, prJsCallHeld(call), &imports);
    const PrWasmModule* module = compile(realm, prJsCallArg(call, 0), options);
    if (module == nullptr)
        return false;
    PrJsValue moduleObject = wrapModule(realm, module, options);
    PrJsValue instance = prJsUndefined();
    return instantiate(realm, prJsCallIncumbentRealm(call), moduleObject, imports, &instance) &&
        prJsCallReturn(call, instantiateResult(realm, moduleObject, instance));
}

// The response that streaming waits for (wasm-web-api-2/#compile-a-potential-webassembly-response): checks it, and
// reads its bytes, which `next` takes with the value that the function holds.
bool streamedResponse(PrJsCall* call, PrJsNativeFn next) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsValue response = prJsCallArg(call, 0);
    if (prJsValueObject(response) == nullptr)
        return typeError(realm, "the argument is not a Response");
    PrJsValue headers = prJsUndefined();
    PrJsValue type = prJsNull();
    if (!prJsValueProperty(realm, response, "headers", &headers))
        return false;
    if (prJsValueObject(headers) != nullptr && !invoke(realm, headers, "get", prJsString(heap, "Content-Type"), &type))
        return false;
    // The header's value without the HTTP tabs and spaces around it, whose case does not matter
    // (wasm-web-api-2/#compile-a-potential-webassembly-response).
    PrStringView value = prJsValueIsString(type) ? prJsStringView(type) : PrStringView{};
    while (value.size != 0 && (value.data[0] == ' ' || value.data[0] == '\t'))
        value = {value.data + 1, value.size - 1};
    while (value.size != 0 && (value.data[value.size - 1] == ' ' || value.data[value.size - 1] == '\t'))
        value.size -= 1;
    if (!prJsValueIsString(type) || !prAsciiEqualsLowered("application/wasm", value))
        return typeError(realm, "the response's MIME type is not application/wasm");
    PrJsValue ok = prJsUndefined();
    if (!prJsValueProperty(realm, response, "ok", &ok))
        return false;
    if (!prJsValueToBoolean(ok))
        return typeError(realm, "the response's status is not ok");
    PrJsValue method = prJsUndefined();
    PrJsValue bytes = prJsUndefined();
    if (!prJsValueProperty(realm, response, "arrayBuffer", &method) || !prJsCall(realm, method, response, nullptr, 0, &bytes))
        return false;
    PrJsObject* steps = prJsObjectCreateFunctionHolding(realm, "", 1, next, nullptr, prJsCallHeld(call));
    PrJsValue promise = prJsUndefined();
    return invoke(realm, bytes, "then", prJsObjectValue(steps), &promise) && prJsCallReturn(call, promise);
}

bool streamedModuleResponse(void* PR_NULLABLE, PrJsCall* call) {
    return streamedResponse(call, streamedModule);
}

bool streamedInstanceResponse(void* PR_NULLABLE, PrJsCall* call) {
    return streamedResponse(call, streamedInstance);
}

// The steps of compileStreaming and instantiateStreaming: once the source resolves to a response, `next` checks it and
// compiles its bytes, holding `held`.
bool streaming(PrJsCall* call, PrJsNativeFn next, PrJsValue held) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsObject* source = prJsObjectCreatePromise(realm);
    prJsPromiseResolve(realm, source, prJsCallArg(call, 0));
    PrJsObject* steps = prJsObjectCreateFunctionHolding(realm, "", 1, next, nullptr, held);
    PrJsValue promise = prJsUndefined();
    return invoke(realm, prJsObjectValue(source), "then", prJsObjectValue(steps), &promise) && prJsCallReturn(call, promise);
}

// WebAssembly.compileStreaming (wasm-web-api-2/#dom-webassembly-compilestreaming).
bool compileStreaming(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    CompileOptions options = {};
    if (!readCompileOptions(realm, prJsCallArg(call, 1), &options))
        return settle(call, false, prJsUndefined());
    return streaming(call, streamedModuleResponse, holdStreaming(realm, prJsUndefined(), options));
}

// WebAssembly.instantiateStreaming (wasm-web-api-2/#dom-webassembly-instantiatestreaming).
bool instantiateStreaming(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue imports = prJsCallArg(call, 1);
    if (!prJsValueIsUndefined(imports) && prJsValueObject(imports) == nullptr)
        return settle(call, typeError(realm, "the import object is not an object"), prJsUndefined());
    CompileOptions options = {};
    if (!readCompileOptions(realm, prJsCallArg(call, 2), &options))
        return settle(call, false, prJsUndefined());
    return streaming(call, streamedInstanceResponse, holdStreaming(realm, imports, options));
}

// ---------------------------------------------------------------------------------------------------------------------
// Definitions

constexpr PrJsMember kModuleMembers[] = {
    jsStaticOperation("exports", 1, moduleExports),
    jsStaticOperation("imports", 1, moduleImports),
    jsStaticOperation("customSections", 2, moduleCustomSections),
};

constexpr PrJsMember kInstanceMembers[] = {jsAttribute("exports", instanceExports)};

constexpr PrJsMember kMemoryMembers[] = {jsOperation("grow", 1, memoryGrow), jsAttribute("buffer", memoryBuffer)};

constexpr PrJsMember kTableMembers[] = {
    jsAttribute("length", tableLength),
    jsOperation("get", 1, tableGet),
    jsOperation("set", 1, tableSet),
    jsOperation("grow", 1, tableGrow),
};

constexpr PrJsMember kGlobalMembers[] = {
    jsOperation("valueOf", 0, globalValueGet),
    jsAttribute("value", globalValueGet, globalValueSet),
};

constexpr PrJsMember kTagMembers[] = {jsOperation("type", 0, tagType)};

constexpr PrJsMember kExceptionMembers[] = {
    jsOperation("getArg", 2, exceptionGetArg),
    jsOperation("is", 1, exceptionIs),
};

constexpr PrJsMember kNamespaceMembers[] = {
    jsAttribute("JSTag", jsTagGet),
    jsOperation("validate", 1, validate),
    jsOperation("compile", 1, compileMethod, PrJsMemberFlag_ReturnsPromise),
    jsOperation("instantiate", 1, instantiateMethod, PrJsMemberFlag_ReturnsPromise),
    jsOperation("compileStreaming", 1, compileStreaming, PrJsMemberFlag_ReturnsPromise),
    jsOperation("instantiateStreaming", 1, instantiateStreaming, PrJsMemberFlag_ReturnsPromise),
    jsOperation("promising", 1, promising),
};

// Defines a class of the namespace, whose constructor takes `length` arguments.
void defineClass(PrJsRealm* realm, PrJsObject* ns, PrStringView name, const PrJsHostClass* hostClass,
        PrJsNativeFn constructor, const PrJsMember* members, uint32_t count, uint32_t length = 1) {
    PrJsClassDesc desc = {
        .name = name,
        .hostClass = hostClass,
        .constructor = constructor,
        .length = length,
        .members = members,
        .memberCount = count,
        .namespaceObject = ns,
        .namespaceName = "WebAssembly",
    };
    prJsRealmDefineClass(realm, &desc, nullptr);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prWasmJsBind(PrJsRealm* realm) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    uint32_t scope = prJsScopeBegin(heap);
    WasmAgent* agent = agentOf(realm);
    PrJsValue error = prJsUndefined();
    prJsValueProperty(realm, prJsObjectValue(prJsRealmGlobal(realm)), "Error", &error);
    WasmRealm* wasm = allocZeroed<WasmRealm>();
    wasm->errorConstructor = error;
    prJsRealmSetData(realm, &kRealmKey, wasm, destroyRealm, traceRealm);

    PrJsObject* ns = prJsObjectCreateInheriting(heap, prJsRealmObjectPrototype(realm));
    prJsObjectDefineSymbol(heap, ns, PrJsWellKnownSymbol_ToStringTag, prJsString(heap, "WebAssembly"),
        PrJsAttribute_Configurable);
    prJsObjectDefineMembers(realm, ns, kNamespaceMembers, countOf(kNamespaceMembers), nullptr);
    defineClass(realm, ns, "Module", &kModuleClass, moduleConstruct, kModuleMembers, countOf(kModuleMembers));
    defineClass(realm, ns, "Instance", &kInstanceClass, instanceConstruct, kInstanceMembers, countOf(kInstanceMembers));
    defineClass(realm, ns, "Memory", &kMemoryClass, memoryConstruct, kMemoryMembers, countOf(kMemoryMembers));
    defineClass(realm, ns, "Table", &kTableClass, tableConstruct, kTableMembers, countOf(kTableMembers));
    defineClass(realm, ns, "Global", &kGlobalClass, globalConstruct, kGlobalMembers, countOf(kGlobalMembers));
    defineClass(realm, ns, "Tag", &kTagClass, tagConstruct, kTagMembers, countOf(kTagMembers));
    defineClass(realm, ns, "Exception", &kExceptionClass, exceptionConstruct, kExceptionMembers,
        countOf(kExceptionMembers), 2);
    defineClass(realm, ns, "Suspending", &kSuspendingClass, suspendingConstruct, nullptr, 0);
    if (agent->jsTag == nullptr)
        agent->jsTag = prWasmTagCreate(agent->store, agent->jsTagType);
    for (uint32_t i = 0; i < ErrorKind_Count; ++i)
        defineError(realm, wasm, ns, ErrorKind(i));

    prJsObjectDefine(heap, prJsRealmGlobal(realm), "WebAssembly", prJsObjectValue(ns), PrJsAttribute_Hidden);
    prJsScopeEnd(heap, scope);
}

PrWasmStore* prWasmJsStore(PrJsHeap* heap) {
    return agentOf(heap)->store;
}
