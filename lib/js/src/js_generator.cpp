// Generators and async generators. A generator function's call runs its parameters, then makes the generator at the
// code's InitialYield, and next, throw and return resume it with what they receive. An async generator's next, throw
// and return queue a request each, and its frame completes the request at the queue's front at each yield and at its
// end. The code that the compiler emits for an async generator awaits what it yields and returns, so its frame suspends
// at its yields and its awaits alike, and the frame tells which.
//
// ecma262 - https://tc39.es/ecma262/#sec-generator-objects
// ecma262 - https://tc39.es/ecma262/#sec-asyncgenerator-objects

#include "js/src/js_generator.h"

#include "js/src/js_compiler.h"
#include "js/src/js_interp.h"
#include "js/src/js_iterator.h"
#include "js/src/js_object.h"
#include "js/src/js_promise.h"
#include "js/src/js_symbol.h"

namespace pr_impl {

namespace {

// %GeneratorPrototype%.next (ecma262/#sec-generator.prototype.next), %GeneratorPrototype%.throw
// (ecma262/#sec-generator.prototype.throw) and %GeneratorPrototype%.return (ecma262/#sec-generator.prototype.return),
// by the magic: the JsResume.
bool generatorResume(JsCallInfo* call) {
    JsObject* generator = jsObjectOf(call->receiver);
    if (generator == nullptr || generator->objectClass != JsObjectClass_Generator)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not a generator");
    return jsGeneratorResume(call->realm, jsAs<JsInternalObject>(generator), jsArg(call, 0),
        JsResume(call->callee->magic), &call->result);
}

void tag(JsRealm* realm, JsObject* object, PrStringView name) {
    JsHeap* heap = realm->heap;
    jsDefineOwn(heap, object, jsWellKnownKey(heap, JsWellKnown_ToStringTag), jsCellValue(jsStringFromText(heap, name)),
        JsPropertyFlag_Configurable);
}

// Rejects a promise with the pending exception, unless the heap terminates. Returns false if it does.
bool rejectPending(JsRealm* realm, JsInternalObject* promise) {
    if (realm->heap->terminating)
        return false;
    jsPromiseReject(realm, promise, jsExceptionTake(realm->heap));
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// The queue of an async generator's requests (ecma262/#sec-asyncgeneratorrequest-records): a record in the generator's
// `home`, whose elements are each request's JsResume, value and promise, from the request at its `length` on.

struct Request {
    JsResume mode;
    PrJsValue value;
    JsInternalObject* promise;
};

bool queueEmpty(const JsInternalObject* generator) {
    const JsInternalObject* queue = static_cast<const JsInternalObject*>(generator->home);
    return queue == nullptr || queue->length * 3 >= queue->elements.count;
}

void enqueue(JsRealm* realm, JsInternalObject* generator, const Request& request) {
    if (generator->home == nullptr) {
        jsWriteBarrier(generator);
        generator->home = jsObjectCreateAs<JsInternalObject>(realm->heap, nullptr, JsObjectClass_Record);
    }
    JsInternalObject* queue = jsAs<JsInternalObject>(generator->home);
    jsWriteBarrier(queue);
    queue->elements.push(jsNumber(request.mode));
    queue->elements.push(request.value);
    queue->elements.push(jsCellValue(request.promise));
}

Request front(const JsInternalObject* generator) {
    const JsInternalObject* queue = static_cast<const JsInternalObject*>(generator->home);
    const PrJsValue* request = queue->elements.data + queue->length * 3;
    return {JsResume(jsNumberOf(request[0])), request[1], jsAs<JsInternalObject>(jsObjectOf(request[2]))};
}

// Takes the request at the front off the queue. The requests that remain move to the queue's start once those taken
// fill half of it, so that a queue that never empties does not grow.
void dequeue(JsInternalObject* generator) {
    JsInternalObject* queue = jsAs<JsInternalObject>(generator->home);
    uint32_t taken = ++queue->length * 3;
    if (taken >= queue->elements.count) {
        queue->length = 0;
        queue->elements.count = 0;
        return;
    }
    if (taken < 48 || taken * 2 < queue->elements.count)
        return;
    // Moving the values within the queue may put one that a marking has not reached where it has.
    jsWriteBarrier(queue);
    uint32_t left = queue->elements.count - taken;
    prMemMove(queue->elements.data, queue->elements.data + taken, left * sizeof(PrJsValue));
    queue->elements.count = left;
    queue->length = 0;
}

// AsyncGeneratorCompleteStep (ecma262/#sec-asyncgeneratorcompletestep): the request at the front completes, with the
// exception `value` if `thrown`, and otherwise with an iterator result of it. Returns false if the heap terminates.
bool completeStep(JsRealm* realm, JsInternalObject* generator, bool thrown, PrJsValue value, bool done) {
    // The promise leaves the queue, so the scope keeps it while resolving it runs script, as a then getter.
    JsInternalObject* promise = front(generator).promise;
    jsScopeKeep(realm->heap, jsCellValue(promise));
    dequeue(generator);
    if (thrown) {
        jsPromiseReject(realm, promise, value);
        return true;
    }
    return jsPromiseResolve(realm, promise, jsCellValue(jsIterResult(realm, value, done)));
}

bool drainQueue(JsRealm* realm, JsInternalObject* generator);

// The functions that AsyncGeneratorAwaitReturn's promise calls, by the magic: 0 for fulfillment and 1 for rejection.
// Each holds the generator in its target.
bool awaitedReturn(JsCallInfo* call) {
    JsInternalObject* generator = jsAs<JsInternalObject>(call->callee->target);
    call->result = kJsUndefined;
    return completeStep(call->realm, generator, call->callee->magic == 1, jsArg(call, 0), true) &&
        drainQueue(call->realm, generator);
}

// AsyncGeneratorAwaitReturn (ecma262/#sec-asyncgeneratorawaitreturn): the return request at the front completes with
// its value once that settles.
bool awaitReturn(JsRealm* realm, JsInternalObject* generator) {
    JsInternalObject* promise = nullptr;
    if (!jsPromiseResolveValue(realm, front(generator).value, &promise)) {
        if (realm->heap->terminating)
            return false;
        return completeStep(realm, generator, true, jsExceptionTake(realm->heap), true) && drainQueue(realm, generator);
    }
    JsNativeObject* onFulfilled = jsNativeCreate(realm, "", 1, awaitedReturn, 0);
    onFulfilled->target = generator;
    JsNativeObject* onRejected = jsNativeCreate(realm, "", 1, awaitedReturn, 1);
    onRejected->target = generator;
    jsPromiseThen(realm, promise, jsCellValue(onFulfilled), jsCellValue(onRejected));
    return true;
}

// AsyncGeneratorDrainQueue (ecma262/#sec-asyncgeneratordrainqueue): completes the requests that wait on a generator
// that has ended, until a return request awaits its value.
bool drainQueue(JsRealm* realm, JsInternalObject* generator) {
    generator->magic = JsGeneratorState_Draining;
    while (!queueEmpty(generator)) {
        Request request = front(generator);
        if (request.mode == JsResume_Return)
            return awaitReturn(realm, generator);
        bool thrown = request.mode == JsResume_Throw;
        if (!completeStep(realm, generator, thrown, thrown ? request.value : kJsUndefined, true))
            return false;
    }
    generator->magic = JsGeneratorState_Completed;
    generator->elements.reset();
    generator->environment = nullptr;
    return true;
}

// %AsyncGeneratorPrototype%.next (ecma262/#sec-asyncgenerator-prototype-next), return
// (ecma262/#sec-asyncgenerator-prototype-return) and throw (ecma262/#sec-asyncgenerator-prototype-throw), by the magic:
// the JsResume. Each returns a promise of what the request completes with.
bool asyncGeneratorMethod(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsResume mode = JsResume(call->callee->magic);
    JsInternalObject* promise = jsPromiseCreate(realm);
    call->result = jsCellValue(promise);
    JsObject* object = jsObjectOf(call->receiver);
    if (object == nullptr || object->objectClass != JsObjectClass_AsyncGenerator) {
        jsThrow(realm, PrJsErrorKind_TypeError, "the receiver is not an async generator");
        return rejectPending(realm, promise);
    }
    JsInternalObject* generator = jsAs<JsInternalObject>(object);
    PrJsValue value = jsArg(call, 0);
    JsGeneratorState state = JsGeneratorState(generator->magic);
    if (mode == JsResume_Throw && state == JsGeneratorState_SuspendedStart) {
        // A generator that has not started ends before its body runs.
        generator->magic = JsGeneratorState_Completed;
        generator->elements.reset();
        generator->environment = nullptr;
        state = JsGeneratorState_Completed;
    }
    if (state == JsGeneratorState_Completed && mode == JsResume_Next)
        return jsPromiseResolve(realm, promise, jsCellValue(jsIterResult(realm, kJsUndefined, true)));
    if (state == JsGeneratorState_Completed && mode == JsResume_Throw) {
        jsPromiseReject(realm, promise, value);
        return true;
    }
    enqueue(realm, generator, {mode, value, promise});
    bool idle = state == JsGeneratorState_SuspendedStart || state == JsGeneratorState_Completed;
    if (mode == JsResume_Return && idle) {
        generator->magic = JsGeneratorState_Draining;
        return awaitReturn(realm, generator);
    }
    if (state == JsGeneratorState_SuspendedStart || state == JsGeneratorState_SuspendedYield)
        return jsAsyncGeneratorResume(realm, generator, value, mode);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// %AsyncFromSyncIteratorPrototype% (ecma262/#sec-%asyncfromsynciteratorprototype%-object)

// The functions that AsyncFromSyncIteratorContinuation's promise calls, by the magic: 0 for fulfillment with a value of
// an iterator that is not done, 1 for one that is done, and 2 for rejection, which closes the sync iterator that it
// holds in its primitive, if it holds one. Each holds the promise that it settles in its target.
bool continued(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* promise = jsAs<JsInternalObject>(call->callee->target);
    PrJsValue value = jsArg(call, 0);
    call->result = kJsUndefined;
    if (call->callee->magic == 2) {
        if (!jsIsUndefined(call->callee->primitive))
            jsIteratorCloseQuietly(realm, call->callee->primitive);
        if (realm->heap->terminating)
            return false;
        jsPromiseReject(realm, promise, value);
        return true;
    }
    return jsPromiseResolve(realm, promise, jsCellValue(jsIterResult(realm, value, call->callee->magic == 1)));
}

// AsyncFromSyncIteratorContinuation (ecma262/#sec-asyncfromsynciteratorcontinuation): settles the promise with the sync
// iterator's result once its value settles. A rejection closes the sync iterator if `closeOnRejection`, and it is not
// done.
bool continuation(JsRealm* realm, JsInternalObject* promise, PrJsValue sync, PrJsValue result, bool closeOnRejection) {
    JsHeap* heap = realm->heap;
    PrJsValue done = kJsUndefined;
    PrJsValue value = kJsUndefined;
    if (!jsGet(realm, result, jsKeyName(heap->nameDone), &done) || !jsGet(realm, result, jsKeyName(heap->nameValue), &value))
        return rejectPending(realm, promise);
    bool finished = jsToBoolean(done);
    bool closing = closeOnRejection && !finished;
    JsInternalObject* wrapper = nullptr;
    if (!jsPromiseResolveValue(realm, value, &wrapper)) {
        if (heap->terminating)
            return false;
        PrJsValue error = jsExceptionTake(heap);
        if (closing)
            jsIteratorCloseQuietly(realm, sync);
        if (heap->terminating)
            return false;
        jsPromiseReject(realm, promise, error);
        return true;
    }
    JsNativeObject* onFulfilled = jsNativeCreate(realm, "", 1, continued, finished ? 1 : 0);
    onFulfilled->target = promise;
    JsNativeObject* onRejected = jsNativeCreate(realm, "", 1, continued, 2);
    onRejected->target = promise;
    onRejected->primitive = closing ? sync : kJsUndefined;
    jsPromiseThen(realm, wrapper, jsCellValue(onFulfilled), jsCellValue(onRejected));
    return true;
}

// %AsyncFromSyncIteratorPrototype%'s next (ecma262/#sec-%asyncfromsynciteratorprototype%.next), return
// (ecma262/#sec-%asyncfromsynciteratorprototype%.return) and throw
// (ecma262/#sec-%asyncfromsynciteratorprototype%.throw), by the magic: the JsResume. Each passes its argument on only
// if it was given one.
bool asyncFromSyncMethod(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = realm->heap;
    JsResume mode = JsResume(call->callee->magic);
    JsInternalObject* promise = jsPromiseCreate(realm);
    call->result = jsCellValue(promise);
    JsObject* object = jsObjectOf(call->receiver);
    if (object == nullptr || object->objectClass != JsObjectClass_AsyncFromSyncIterator) {
        jsThrow(realm, PrJsErrorKind_TypeError, "the receiver is not an async-from-sync iterator");
        return rejectPending(realm, promise);
    }
    const JsInternalObject* iterator = jsAs<JsInternalObject>(object);
    PrJsValue sync = iterator->primitive;
    PrJsValue value = jsArg(call, 0);
    uint32_t argc = call->argc > 0 ? 1 : 0;
    PrJsValue method = iterator->elements.data[0];
    if (mode != JsResume_Next) {
        JsKey key = jsKeyName(jsNameFromText(heap, mode == JsResume_Throw ? "throw" : "return"));
        if (!jsGetMethod(realm, sync, key, &method))
            return rejectPending(realm, promise);
        if (jsIsUndefined(method) && mode == JsResume_Return)
            return jsPromiseResolve(realm, promise, jsCellValue(jsIterResult(realm, value, true)));
        if (jsIsUndefined(method)) {
            // The sync iterator cannot take the exception: it closes, and the protocol's error rejects the promise.
            if (jsIteratorClose(realm, sync))
                jsThrow(realm, PrJsErrorKind_TypeError, "the iterator has no throw method");
            return rejectPending(realm, promise);
        }
    }
    PrJsValue result = kJsUndefined;
    if (!jsCall(realm, method, sync, &value, argc, &result))
        return rejectPending(realm, promise);
    if (jsObjectOf(result) == nullptr) {
        jsThrow(realm, PrJsErrorKind_TypeError, "an iterator's result is not an object");
        return rejectPending(realm, promise);
    }
    return continuation(realm, promise, sync, result, mode != JsResume_Return);
}

bool returnThis(JsCallInfo* call) {
    call->result = call->receiver;
    return true;
}

void defineMethods(JsRealm* realm, JsObject* object, JsNativeFn native) {
    struct Method {
        PrStringView name;
        JsResume mode;
    };
    const Method methods[] = {{"next", JsResume_Next}, {"return", JsResume_Return}, {"throw", JsResume_Throw}};
    for (const Method& m : methods)
        jsDefineNamed(realm, object, m.name, jsCellValue(jsNativeCreate(realm, m.name, 1, native, m.mode)),
            JsPropertyFlag_Hidden);
}

// Defines a constructor of functions that no global names, as %GeneratorFunction% is, whose native is the Function
// constructor's with `magic`, and its prototype, whose own prototype is `instances`'.
JsObject* functionKind(JsRealm* realm, JsObject* functionConstructor, PrStringView name, uint32_t magic,
        JsObject* PR_NULLABLE instances) {
    JsHeap* heap = realm->heap;
    JsObject* functions = jsObjectCreate(heap, realm->functionPrototype, JsObjectClass_Plain);
    if (instances != nullptr) {
        // The two prototypes name each other, and neither can be written.
        jsDefineOwn(heap, functions, jsKeyName(heap->namePrototype), jsCellValue(instances),
            JsPropertyFlag_Configurable);
        jsDefineOwn(heap, instances, jsKeyName(heap->nameConstructor), jsCellValue(functions),
            JsPropertyFlag_Configurable);
    }
    tag(realm, functions, name);
    JsNativeFn native = jsAs<JsNativeObject>(functionConstructor)->native;
    JsObject* constructor = jsNativeCreate(realm, name, 1, native, magic);
    constructor->isConstructor = true;
    jsObjectSetProto(heap, constructor, functionConstructor);
    jsDefineOwn(heap, constructor, jsKeyName(heap->namePrototype), jsCellValue(functions), 0);
    jsDefineOwn(heap, functions, jsKeyName(heap->nameConstructor), jsCellValue(constructor),
        JsPropertyFlag_Configurable);
    return functions;
}

} // namespace

bool jsAsyncGeneratorResume(JsRealm* realm, JsInternalObject* generator, PrJsValue value, uint8_t mode) {
    JsHeap* heap = realm->heap;
    for (;;) {
        PrJsValue result = kJsUndefined;
        bool suspended = false;
        bool awaiting = false;
        bool ok = jsFrameResume(realm, generator, value, mode, &result, &suspended, &awaiting);
        if (heap->terminating)
            return false;
        if (awaiting) {
            generator->magic = JsGeneratorState_Executing;
            return true;
        }
        if (!suspended) {
            // AsyncGeneratorStart's end (ecma262/#sec-asyncgeneratorstart): what the body returned or threw completes
            // the request at the front, and the generator completes the rest.
            bool thrown = !ok;
            if (thrown)
                result = jsExceptionTake(heap);
            generator->magic = JsGeneratorState_Draining;
            return completeStep(realm, generator, thrown, result, true) && drainQueue(realm, generator);
        }
        // AsyncGeneratorYield (ecma262/#sec-asyncgeneratoryield): the request at the front completes with the value,
        // and the next request, if one waits, resumes the generator without suspending it. The generator executes until
        // then, so that a request that script makes as the completion runs, as a then getter does, only waits.
        generator->magic = JsGeneratorState_Executing;
        if (!completeStep(realm, generator, false, result, false))
            return false;
        if (queueEmpty(generator)) {
            generator->magic = JsGeneratorState_SuspendedYield;
            return true;
        }
        Request next = front(generator);
        value = next.value;
        mode = next.mode;
    }
}

bool jsGetAsyncIterator(JsRealm* realm, PrJsValue value, JsIteratorRecord* out) {
    JsHeap* heap = realm->heap;
    PrJsValue method = kJsUndefined;
    if (!jsGetMethod(realm, value, jsWellKnownKey(heap, JsWellKnown_AsyncIterator), &method))
        return false;
    if (!jsIsUndefined(method))
        return jsGetIteratorFromMethod(realm, value, method, out);
    JsIteratorRecord sync = {};
    return jsGetIterator(realm, value, &sync) && jsCreateAsyncFromSyncIterator(realm, sync, out);
}

bool jsCreateAsyncFromSyncIterator(JsRealm* realm, const JsIteratorRecord& sync, JsIteratorRecord* out) {
    JsHeap* heap = realm->heap;
    JsInternalObject* iterator = jsObjectCreateAs<JsInternalObject>(heap, realm->asyncFromSyncIteratorPrototype,
        JsObjectClass_AsyncFromSyncIterator);
    iterator->primitive = sync.iterator;
    iterator->elements.push(sync.next);
    *out = {jsCellValue(iterator), kJsUndefined};
    return jsGet(realm, out->iterator, jsKeyName(heap->nameNext), &out->next);
}

void jsGeneratorInit(JsRealm* realm, JsObject* functionConstructor) {
    JsHeap* heap = realm->heap;
    JsObject* generators = jsObjectCreate(heap, realm->iteratorPrototype, JsObjectClass_Plain);
    realm->generatorPrototype = generators;
    tag(realm, generators, "Generator");
    defineMethods(realm, generators, generatorResume);
    realm->generatorFunctionPrototype = functionKind(realm, functionConstructor, "GeneratorFunction", 1, generators);

    // %AsyncFunction%, whose functions' calls are no objects' constructors.
    realm->asyncFunctionPrototype = functionKind(realm, functionConstructor, "AsyncFunction", 2, nullptr);

    // %AsyncIteratorPrototype% (ecma262/#sec-asynciteratorprototype), whose Symbol.asyncIterator returns the iterator.
    JsObject* asyncIterators = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    realm->asyncIteratorPrototype = asyncIterators;
    JsNativeObject* asyncIterator = jsNativeCreate(realm, "[Symbol.asyncIterator]", 0, returnThis, 0);
    jsDefineOwn(heap, asyncIterators, jsWellKnownKey(heap, JsWellKnown_AsyncIterator), jsCellValue(asyncIterator),
        JsPropertyFlag_Hidden);

    JsObject* asyncGenerators = jsObjectCreate(heap, asyncIterators, JsObjectClass_Plain);
    realm->asyncGeneratorPrototype = asyncGenerators;
    tag(realm, asyncGenerators, "AsyncGenerator");
    defineMethods(realm, asyncGenerators, asyncGeneratorMethod);
    realm->asyncGeneratorFunctionPrototype =
        functionKind(realm, functionConstructor, "AsyncGeneratorFunction", 3, asyncGenerators);

    JsObject* asyncFromSync = jsObjectCreate(heap, asyncIterators, JsObjectClass_Plain);
    realm->asyncFromSyncIteratorPrototype = asyncFromSync;
    defineMethods(realm, asyncFromSync, asyncFromSyncMethod);
}

} // namespace pr_impl
