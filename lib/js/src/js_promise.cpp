// Promises. A promise's state is its `magic`, its result its `primitive`, whether it is handled ([[PromiseIsHandled]])
// its `length`, and while it is pending, its reactions are its `elements`: objects that no script reaches, each the
// elements of one then(): its capability's promise, resolve and reject, or undefined for a then() without one, and its
// handlers for fulfillment and rejection. A resolving function's `target` is the record of its pair, whose `magic` says
// whether the pair was used, and whose `target` is the promise.
//
// ecma262 - https://tc39.es/ecma262/#sec-promise-objects

#include "js/src/js_promise.h"

#include "js/src/js_api.h"
#include "js/src/js_interp.h"
#include "js/src/js_iterator.h"
#include "js/src/js_object.h"
#include "js/src/js_symbol.h"

namespace pr_impl {

namespace {

// The elements of a reaction.
constexpr uint32_t kReactionPromise = 0;
constexpr uint32_t kReactionResolve = 1;
constexpr uint32_t kReactionReject = 2;
constexpr uint32_t kReactionFulfilled = 3;
constexpr uint32_t kReactionRejected = 4;
constexpr uint32_t kReactionCount = 5;

// What a reaction job does: run the fulfillment handler or the rejection one.
constexpr uintptr_t kFulfill = 1;
constexpr uintptr_t kReject = 2;

bool result(JsCallInfo* call, PrJsValue value) {
    call->result = value;
    return true;
}

bool isCallable(PrJsValue value) {
    JsObject* object = jsObjectOf(value);
    return object != nullptr && jsIsCallable(object);
}

JsInternalObject* PR_NULLABLE promiseOf(PrJsValue value) {
    JsObject* object = jsObjectOf(value);
    return object != nullptr && object->objectClass == JsObjectClass_Promise ? jsAs<JsInternalObject>(object) : nullptr;
}

JsInternalObject* internalObject(JsHeap* heap) {
    return jsObjectCreateAs<JsInternalObject>(heap, nullptr, JsObjectClass_Record);
}

// The capability of a then(): a promise and the functions that resolve and reject it.
struct Capability {
    PrJsValue promise;
    PrJsValue resolve;
    PrJsValue reject;
};

bool reactionJob(JsRealm* realm, const JsJob* job);
bool thenableJob(JsRealm* realm, const JsJob* job);

// Queues the job of a reaction, with the promise's result, as TriggerPromiseReactions
// (ecma262/#sec-triggerpromisereactions) does.
void queueReaction(JsRealm* realm, JsInternalObject* reaction, PrJsValue argument, uintptr_t type) {
    jsEnqueueJob(realm->heap, {
        .realm = realm, .fn = reactionJob, .data = reinterpret_cast<void*>(type),
            .values = {jsCellValue(reaction), argument, kJsUndefined},
    });
}

// HostPromiseRejectionTracker (ecma262/#sec-host-promise-rejection-tracker), the host's if it has one.
void trackRejection(JsRealm* realm, JsInternalObject* promise, bool handled) {
    JsHeap* heap = realm->heap;
    if (heap->rejectionFn == nullptr)
        return;
    jsScopeKeep(heap, jsCellValue(promise));
    heap->rejectionFn(heap->rejectionContext, static_cast<PrJsRealm*>(realm), jsApiObject(promise), promise->primitive, handled);
}

// FulfillPromise (ecma262/#sec-fulfillpromise) and RejectPromise (ecma262/#sec-rejectpromise): settles a pending
// promise, and queues its reactions. A rejected promise without a handler is the host's to track.
void settle(JsRealm* realm, JsInternalObject* promise, PrJsValue value, JsPromiseState state) {
    PR_ASSERT(promise->magic == JsPromiseState_Pending);
    jsWriteBarrier(promise);
    RawArray<PrJsValue> reactions = promise->elements;
    promise->elements = {};
    promise->magic = state;
    promise->primitive = value;
    for (uint32_t i = 0; i < reactions.count; ++i)
        queueReaction(realm, jsAs<JsInternalObject>(jsObjectOf(reactions.data[i])), value,
            state == JsPromiseState_Fulfilled ? kFulfill : kReject);
    reactions.reset();
    if (state == JsPromiseState_Rejected && promise->length == 0)
        trackRejection(realm, promise, false);
}

// CreateResolvingFunctions (ecma262/#sec-createresolvingfunctions): the resolve and reject of a promise, which share
// whether either was called.
void resolvingFunctions(JsRealm* realm, JsInternalObject* promise, PrJsValue* resolve, PrJsValue* reject);

// The resolve and reject functions that CreateResolvingFunctions (ecma262/#sec-createresolvingfunctions) makes, by the
// magic: 0 and 1.
bool resolvingFunction(JsCallInfo* call) {
    JsInternalObject* record = jsAs<JsInternalObject>(call->callee->target);
    if (record->magic != 0)
        return result(call, kJsUndefined);
    record->magic = 1;
    JsInternalObject* promise = jsAs<JsInternalObject>(record->target);
    if (call->callee->magic == 1) {
        jsPromiseReject(call->realm, promise, jsArg(call, 0));
        return result(call, kJsUndefined);
    }
    return jsPromiseResolve(call->realm, promise, jsArg(call, 0)) && result(call, kJsUndefined);
}

void resolvingFunctions(JsRealm* realm, JsInternalObject* promise, PrJsValue* resolve, PrJsValue* reject) {
    JsInternalObject* record = internalObject(realm->heap);
    record->target = promise;
    JsNativeObject* resolver = jsNativeCreate(realm, "", 1, resolvingFunction, 0);
    resolver->target = record;
    JsNativeObject* rejecter = jsNativeCreate(realm, "", 1, resolvingFunction, 1);
    rejecter->target = record;
    *resolve = jsCellValue(resolver);
    *reject = jsCellValue(rejecter);
}

// The job of NewPromiseReactionJob (ecma262/#sec-newpromisereactionjob): the handler's result settles the capability's
// promise.
bool reactionJob(JsRealm* realm, const JsJob* job) {
    JsInternalObject* reaction = jsAs<JsInternalObject>(jsObjectOf(job->values[0]));
    PrJsValue argument = job->values[1];
    bool fulfilled = reinterpret_cast<uintptr_t>(job->data) == kFulfill;
    PrJsValue handler = reaction->elements.data[fulfilled ? kReactionFulfilled : kReactionRejected];
    PrJsValue value = argument;
    bool ok = fulfilled;
    if (!jsIsUndefined(handler)) {
        ok = jsCall(realm, handler, kJsUndefined, &argument, 1, &value);
        if (!ok) {
            if (realm->heap->terminating)
                return false;
            value = realm->heap->exception;
            realm->heap->exception = kJsUndefined;
            realm->heap->hasException = false;
        }
    }
    PrJsValue settle = reaction->elements.data[ok ? kReactionResolve : kReactionReject];
    if (jsIsUndefined(reaction->elements.data[kReactionPromise]))
        return true;
    PrJsValue ignored = kJsUndefined;
    return jsCall(realm, settle, kJsUndefined, &value, 1, &ignored);
}

// NewPromiseResolveThenableJob's (ecma262/#sec-newpromiseresolvethenablejob) job: the thenable's then() resolves the
// promise.
bool thenableJob(JsRealm* realm, const JsJob* job) {
    JsInternalObject* promise = jsAs<JsInternalObject>(jsObjectOf(job->values[0]));
    PrJsValue resolve = kJsUndefined;
    PrJsValue reject = kJsUndefined;
    resolvingFunctions(realm, promise, &resolve, &reject);
    PrJsValue args[2] = {resolve, reject};
    PrJsValue ignored = kJsUndefined;
    if (jsCall(realm, job->values[2], job->values[1], args, 2, &ignored))
        return true;
    if (realm->heap->terminating)
        return false;
    PrJsValue error = realm->heap->exception;
    realm->heap->exception = kJsUndefined;
    realm->heap->hasException = false;
    return jsCall(realm, reject, kJsUndefined, &error, 1, &ignored);
}

// Takes the pending exception, for a step that turns it into a rejection. Returns false if script is being stopped,
// whose exception no step takes.
bool takeException(JsRealm* realm, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    if (heap->terminating)
        return false;
    *out = heap->exception;
    heap->exception = kJsUndefined;
    heap->hasException = false;
    return true;
}

// PerformPromiseThen (ecma262/#sec-performpromisethen): a reaction for each handler that is callable, run now if the
// promise has settled.
void performThen(JsRealm* realm, JsInternalObject* promise, PrJsValue onFulfilled, PrJsValue onRejected,
        const Capability* PR_NULLABLE capability) {
    JsInternalObject* reaction = internalObject(realm->heap);
    reaction->elements.resize(kReactionCount);
    for (uint32_t i = 0; i < kReactionCount; ++i)
        reaction->elements.data[i] = kJsUndefined;
    if (capability != nullptr) {
        reaction->elements.data[kReactionPromise] = capability->promise;
        reaction->elements.data[kReactionResolve] = capability->resolve;
        reaction->elements.data[kReactionReject] = capability->reject;
    }
    reaction->elements.data[kReactionFulfilled] = isCallable(onFulfilled) ? onFulfilled : kJsUndefined;
    reaction->elements.data[kReactionRejected] = isCallable(onRejected) ? onRejected : kJsUndefined;
    if (promise->magic == JsPromiseState_Pending) {
        jsWriteBarrier(promise);
        promise->elements.push(jsCellValue(reaction));
    } else {
        queueReaction(realm, reaction, promise->primitive, promise->magic == JsPromiseState_Fulfilled ? kFulfill : kReject);
        if (promise->magic == JsPromiseState_Rejected && promise->length == 0)
            trackRejection(realm, promise, true);
    }
    promise->length = 1;
}

// GetCapabilitiesExecutor: the executor that NewPromiseCapability (ecma262/#sec-newpromisecapability) passes, which
// keeps the resolve and reject that the constructor gives it in its record's elements.
bool capabilitiesExecutor(JsCallInfo* call) {
    JsInternalObject* record = jsAs<JsInternalObject>(call->callee->target);
    if (!jsIsUndefined(record->elements.data[0]) || !jsIsUndefined(record->elements.data[1]))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the promise's executor was already called");
    jsWriteBarrier(record);
    record->elements.data[0] = jsArg(call, 0);
    record->elements.data[1] = jsArg(call, 1);
    return result(call, kJsUndefined);
}

JsObject* intrinsicPromise(JsRealm* realm) {
    return realm->promiseConstructor;
}

// NewPromiseCapability (ecma262/#sec-newpromisecapability). %Promise% makes its promise without the executor, which no
// script could tell apart.
bool newCapability(JsRealm* realm, PrJsValue constructor, Capability* out) {
    if (jsObjectOf(constructor) == intrinsicPromise(realm)) {
        JsInternalObject* promise = jsPromiseCreate(realm);
        out->promise = jsCellValue(promise);
        resolvingFunctions(realm, promise, &out->resolve, &out->reject);
        return true;
    }
    if (!jsIsConstructor(constructor))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the promise's constructor is not a constructor");
    JsInternalObject* record = internalObject(realm->heap);
    record->elements.push(kJsUndefined);
    record->elements.push(kJsUndefined);
    JsNativeObject* executor = jsNativeCreate(realm, "", 2, capabilitiesExecutor);
    executor->target = record;
    PrJsValue executorValue = jsCellValue(executor);
    if (!jsConstruct(realm, constructor, &executorValue, 1, constructor, &out->promise))
        return false;
    out->resolve = record->elements.data[0];
    out->reject = record->elements.data[1];
    if (!isCallable(out->resolve) || !isCallable(out->reject))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the promise's executor did not get functions");
    return true;
}

// SpeciesConstructor (ecma262/#sec-speciesconstructor) with %Promise%.
bool speciesConstructor(JsRealm* realm, PrJsValue object, PrJsValue* out) {
    return jsSpeciesConstructor(realm, object, jsCellValue(intrinsicPromise(realm)), out);
}

// PromiseResolve (ecma262/#sec-promise-resolve).
bool promiseResolve(JsRealm* realm, PrJsValue constructor, PrJsValue value, PrJsValue* out) {
    if (promiseOf(value) != nullptr) {
        PrJsValue valueConstructor = kJsUndefined;
        if (!jsGet(realm, value, jsKeyName(realm->heap->nameConstructor), &valueConstructor))
            return false;
        if (jsSameValue(valueConstructor, constructor)) {
            *out = value;
            return true;
        }
    }
    Capability capability = {};
    if (!newCapability(realm, constructor, &capability))
        return false;
    PrJsValue ignored = kJsUndefined;
    if (!jsCall(realm, capability.resolve, kJsUndefined, &value, 1, &ignored))
        return false;
    *out = capability.promise;
    return true;
}

// Invoke (ecma262/#sec-invoke).
bool invoke(JsRealm* realm, PrJsValue value, PrStringView name, const PrJsValue* args, uint32_t argc, PrJsValue* out) {
    PrJsValue function = kJsUndefined;
    return jsGetNamed(realm, value, name, &function) && jsCall(realm, function, value, args, argc, out);
}

// Rejects the capability with the pending exception, and returns its promise: IfAbruptRejectPromise
// (ecma262/#sec-ifabruptrejectpromise).
bool rejectAbrupt(JsCallInfo* call, const Capability& capability) {
    PrJsValue error = kJsUndefined;
    if (!takeException(call->realm, &error))
        return false;
    PrJsValue ignored = kJsUndefined;
    return jsCall(call->realm, capability.reject, kJsUndefined, &error, 1, &ignored) &&
        result(call, capability.promise);
}

// ---------------------------------------------------------------------------------------------------------------------
// Promise

// Promise (ecma262/#sec-promise-executor).
bool promiseConstruct(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    if (!call->construct)
        return jsThrow(realm, PrJsErrorKind_TypeError, "Promise is called without new");
    PrJsValue executor = jsArg(call, 0);
    if (!isCallable(executor))
        return jsThrow(realm, PrJsErrorKind_TypeError, "a promise's executor is not a function");
    JsObject* proto = nullptr;
    if (!jsPrototypeFromConstructor(realm, call->newTarget, [](const JsRealm* r) { return r->promisePrototype; }, &proto))
        return false;
    JsInternalObject* promise = jsObjectCreateAs<JsInternalObject>(call->heap, proto, JsObjectClass_Promise);
    promise->magic = JsPromiseState_Pending;
    promise->primitive = kJsUndefined;
    PrJsValue functions[2] = {};
    resolvingFunctions(realm, promise, &functions[0], &functions[1]);
    PrJsValue ignored = kJsUndefined;
    if (!jsCall(realm, executor, kJsUndefined, functions, 2, &ignored)) {
        PrJsValue error = kJsUndefined;
        if (!takeException(realm, &error) || !jsCall(realm, functions[1], kJsUndefined, &error, 1, &ignored))
            return false;
    }
    return result(call, jsCellValue(promise));
}

// Promise.prototype.then (ecma262/#sec-promise.prototype.then).
bool promiseThen(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* promise = promiseOf(call->receiver);
    if (promise == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the receiver is not a promise");
    PrJsValue constructor = kJsUndefined;
    Capability capability = {};
    if (!speciesConstructor(realm, call->receiver, &constructor) || !newCapability(realm, constructor, &capability))
        return false;
    performThen(realm, promise, jsArg(call, 0), jsArg(call, 1), &capability);
    return result(call, capability.promise);
}

// Promise.prototype.catch (ecma262/#sec-promise.prototype.catch).
bool promiseCatch(JsCallInfo* call) {
    PrJsValue args[2] = {kJsUndefined, jsArg(call, 0)};
    return invoke(call->realm, call->receiver, "then", args, 2, &call->result);
}

// The functions that Promise.prototype.finally (ecma262/#sec-promise.prototype.finally) passes to then(), by the magic:
// 0 runs onFinally then gives the value, and 1 runs it then throws the reason. Each holds onFinally in its primitive
// and the constructor in its target.
bool finallyStep(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    PrJsValue onFinally = call->callee->primitive;
    PrJsValue outcome = kJsUndefined;
    if (!jsCall(realm, onFinally, kJsUndefined, nullptr, 0, &outcome))
        return false;
    PrJsValue promise = kJsUndefined;
    if (!promiseResolve(realm, jsCellValue(call->callee->target), outcome, &promise))
        return false;
    // A thunk that gives the value, or a thrower of the reason, after onFinally's promise.
    JsNativeObject* thunk = jsNativeCreate(realm, "", 0, [](JsCallInfo* inner) {
        if (inner->callee->magic == 1)
            return jsThrowValue(inner->heap, inner->callee->primitive);
        return result(inner, inner->callee->primitive);
    }, call->callee->magic);
    thunk->primitive = jsArg(call, 0);
    PrJsValue thunkValue = jsCellValue(thunk);
    return invoke(realm, promise, "then", &thunkValue, 1, &call->result);
}

// Promise.prototype.finally (ecma262/#sec-promise.prototype.finally).
bool promiseFinally(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    if (jsObjectOf(call->receiver) == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the receiver is not an object");
    PrJsValue constructor = kJsUndefined;
    if (!speciesConstructor(realm, call->receiver, &constructor))
        return false;
    PrJsValue onFinally = jsArg(call, 0);
    PrJsValue handlers[2] = {onFinally, onFinally};
    if (isCallable(onFinally)) {
        for (uint32_t i = 0; i < 2; ++i) {
            JsNativeObject* step = jsNativeCreate(realm, "", 1, finallyStep, i);
            step->primitive = onFinally;
            step->target = jsObjectOf(constructor);
            handlers[i] = jsCellValue(step);
        }
    }
    return invoke(realm, call->receiver, "then", handlers, 2, &call->result);
}

// Promise.resolve (ecma262/#sec-promise.resolve).
bool promiseResolveStatic(JsCallInfo* call) {
    if (jsObjectOf(call->receiver) == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "Promise.resolve's receiver is not an object");
    return promiseResolve(call->realm, call->receiver, jsArg(call, 0), &call->result);
}

// Promise.reject (ecma262/#sec-promise.reject).
bool promiseRejectStatic(JsCallInfo* call) {
    Capability capability = {};
    if (!newCapability(call->realm, call->receiver, &capability))
        return false;
    PrJsValue reason = jsArg(call, 0);
    PrJsValue ignored = kJsUndefined;
    return jsCall(call->realm, capability.reject, kJsUndefined, &reason, 1, &ignored) &&
        result(call, capability.promise);
}

// Promise.withResolvers (ecma262/#sec-promise.withResolvers).
bool promiseWithResolvers(JsCallInfo* call) {
    Capability capability = {};
    if (!newCapability(call->realm, call->receiver, &capability))
        return false;
    JsObject* object = jsObjectCreate(call->heap, call->realm->objectPrototype, JsObjectClass_Plain);
    jsDefineNamed(call->realm, object, "promise", capability.promise, JsPropertyFlag_Default);
    jsDefineNamed(call->realm, object, "resolve", capability.resolve, JsPropertyFlag_Default);
    jsDefineNamed(call->realm, object, "reject", capability.reject, JsPropertyFlag_Default);
    return result(call, jsCellValue(object));
}

// Promise.try(callback, ...args) (ecma262/#sec-promise.try): the callback's result as PromiseResolve makes it a promise
// of the receiver, which a promise of the receiver already is, or a promise rejected with what the callback throws.
bool promiseTry(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    if (jsObjectOf(call->receiver) == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "Promise.try's receiver is not an object");
    PrJsValue value = kJsUndefined;
    const PrJsValue* args = call->argc > 1 ? call->args + 1 : nullptr;
    if (jsCall(realm, jsArg(call, 0), kJsUndefined, args, call->argc > 1 ? call->argc - 1 : 0, &value)) {
        PrJsValue promise = kJsUndefined;
        return promiseResolve(realm, call->receiver, value, &promise) && result(call, promise);
    }
    if (!takeException(realm, &value))
        return false;
    Capability capability = {};
    if (!newCapability(realm, call->receiver, &capability))
        return false;
    PrJsValue ignored = kJsUndefined;
    return jsCall(realm, capability.reject, kJsUndefined, &value, 1, &ignored) && result(call, capability.promise);
}

// The combinators: all, allSettled, any and race, by the magic.
enum {
    Combinator_All,
    Combinator_AllSettled,
    Combinator_Any,
    Combinator_Race,
};
typedef uint8_t Combinator;

// A combinator's shared state, an object that no script reaches: its `magic` counts the elements that remain, its
// target is the array of the values or the errors, and its elements are the capability's resolve and reject. An
// element's record is another, whose `magic` says whether a function of the element was called, whose `length` is the
// element's index, and whose target is the shared state.
constexpr uint32_t kStateResolve = 0;
constexpr uint32_t kStateReject = 1;

// An AggregateError (ecma262/#sec-aggregate-error) of `errors`, with no message.
PrJsValue aggregateError(JsRealm* realm, JsObject* errors) {
    JsObject* error = jsObjectCreate(realm->heap, realm->errorPrototypes[PrJsErrorKind_AggregateError],
        JsObjectClass_Error);
    jsDefineNamed(realm, error, "errors", jsCellValue(errors), JsPropertyFlag_Hidden);
    return jsCellValue(error);
}

// Settles the combinator's capability once no element remains: all and allSettled resolve with the values, and any
// rejects with the errors.
bool finishCombinator(JsRealm* realm, JsInternalObject* state, uint32_t combinator) {
    PrJsValue ignored = kJsUndefined;
    if (combinator == Combinator_Any) {
        PrJsValue error = aggregateError(realm, state->target);
        return jsCall(realm, state->elements.data[kStateReject], kJsUndefined, &error, 1, &ignored);
    }
    PrJsValue values = jsCellValue(state->target);
    return jsCall(realm, state->elements.data[kStateResolve], kJsUndefined, &values, 1, &ignored);
}

// An element function of Promise.all (ecma262/#sec-promise.all), Promise.allSettled (ecma262/#sec-promise.allsettled)
// or Promise.any (ecma262/#sec-promise.any), by the magic: the combinator, and in the bit above, whether it takes a
// rejection. Its target is its element's record.
bool combinatorElement(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* record = jsAs<JsInternalObject>(call->callee->target);
    if (record->magic != 0)
        return result(call, kJsUndefined);
    record->magic = 1;
    JsInternalObject* state = jsAs<JsInternalObject>(record->target);
    uint32_t combinator = call->callee->magic & 0xff;
    bool rejection = (call->callee->magic >> 8) != 0;
    PrJsValue value = jsArg(call, 0);
    if (combinator == Combinator_AllSettled) {
        JsObject* outcome = jsObjectCreate(call->heap, realm->objectPrototype, JsObjectClass_Plain);
        PrStringView status = rejection ? "rejected" : "fulfilled";
        jsDefineNamed(realm, outcome, "status", jsCellValue(jsStringFromText(call->heap, status)),
            JsPropertyFlag_Default);
        jsDefineNamed(realm, outcome, rejection ? "reason" : "value", value, JsPropertyFlag_Default);
        value = jsCellValue(outcome);
    }
    JsArrayObject* values = jsAs<JsArrayObject>(state->target);
    jsWriteBarrier(values);
    values->elements.data[record->length] = value;
    if (--state->magic == 0 && !finishCombinator(realm, state, combinator))
        return false;
    return result(call, kJsUndefined);
}

// The element function of one element, which shares its record with the other of its pair.
PrJsValue elementFunction(JsRealm* realm, JsInternalObject* record, uint32_t combinator, bool rejection) {
    JsNativeObject* function = jsNativeCreate(realm, "", 1, combinatorElement, combinator | (rejection ? 0x100u : 0u));
    function->target = record;
    return jsCellValue(function);
}

// Promise.all (ecma262/#sec-promise.all), Promise.allSettled (ecma262/#sec-promise.allsettled), Promise.any
// (ecma262/#sec-promise.any) and Promise.race (ecma262/#sec-promise.race).
bool promiseCombinator(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    Combinator combinator = Combinator(call->callee->magic);
    PrJsValue constructor = call->receiver;
    Capability capability = {};
    if (!newCapability(realm, constructor, &capability))
        return false;
    // GetPromiseResolve (ecma262/#sec-getpromiseresolve), then GetIterator (ecma262/#sec-getiterator): either's failure
    // rejects the promise.
    PrJsValue resolve = kJsUndefined;
    if (!jsGetNamed(realm, constructor, "resolve", &resolve))
        return rejectAbrupt(call, capability);
    if (!isCallable(resolve)) {
        jsThrow(realm, PrJsErrorKind_TypeError, "the constructor's resolve is not a function");
        return rejectAbrupt(call, capability);
    }
    JsIteratorRecord iterator = {};
    if (!jsGetIterator(realm, jsArg(call, 0), &iterator))
        return rejectAbrupt(call, capability);
    JsInternalObject* state = internalObject(heap);
    state->magic = 1;
    state->target = jsArrayCreate(heap, realm, 0);
    state->elements.push(capability.resolve);
    state->elements.push(capability.reject);
    // Each step's values are the promises' and the state's once their handlers are added, which the scope then keeps no
    // longer.
    uint32_t mark = heap->scope.count;
    for (uint32_t index = 0;; ++index, jsScopeRestore(heap, mark)) {
        PrJsValue next = kJsUndefined;
        bool done = false;
        // A failure of the iterator itself leaves it unclosed.
        if (!jsIteratorStep(realm, iterator, &next, &done))
            return rejectAbrupt(call, capability);
        if (done) {
            if (combinator != Combinator_Race && --state->magic == 0 && !finishCombinator(realm, state, combinator))
                return rejectAbrupt(call, capability);
            return result(call, capability.promise);
        }
        PrJsValue nextPromise = kJsUndefined;
        PrJsValue handlers[2] = {capability.resolve, capability.reject};
        bool ok = jsCall(realm, resolve, constructor, &next, 1, &nextPromise);
        if (ok && combinator != Combinator_Race) {
            jsArrayPush(state->target, kJsUndefined);
            JsInternalObject* record = internalObject(heap);
            record->length = index;
            record->target = state;
            if (combinator != Combinator_Any)
                handlers[0] = elementFunction(realm, record, combinator, false);
            if (combinator != Combinator_All)
                handlers[1] = elementFunction(realm, record, combinator, true);
            ++state->magic;
        }
        PrJsValue ignored = kJsUndefined;
        if (ok)
            ok = invoke(realm, nextPromise, "then", handlers, 2, &ignored);
        if (!ok) {
            jsIteratorCloseQuietly(realm, iterator.iterator);
            return rejectAbrupt(call, capability);
        }
    }
}

bool speciesGetter(JsCallInfo* call) {
    return result(call, call->receiver);
}

void method(JsRealm* realm, JsObject* target, PrStringView name, uint32_t length, JsNativeFn fn, uint32_t magic = 0) {
    jsDefineNamed(realm, target, name, jsCellValue(jsNativeCreate(realm, name, length, fn, magic)),
        JsPropertyFlag_Hidden);
}

} // namespace

JsInternalObject* jsPromiseCreate(JsRealm* realm) {
    JsInternalObject* promise = jsObjectCreateAs<JsInternalObject>(realm->heap, realm->promisePrototype,
        JsObjectClass_Promise);
    promise->magic = JsPromiseState_Pending;
    promise->primitive = kJsUndefined;
    return promise;
}

bool jsPromiseResolve(JsRealm* realm, JsInternalObject* promise, PrJsValue resolution) {
    if (promise->magic != JsPromiseState_Pending)
        return true;
    if (jsObjectOf(resolution) == promise) {
        jsThrow(realm, PrJsErrorKind_TypeError, "a promise cannot resolve with itself");
        PrJsValue error = kJsUndefined;
        if (!takeException(realm, &error))
            return false;
        jsPromiseReject(realm, promise, error);
        return true;
    }
    if (jsObjectOf(resolution) == nullptr) {
        settle(realm, promise, resolution, JsPromiseState_Fulfilled);
        return true;
    }
    PrJsValue then = kJsUndefined;
    if (!jsGet(realm, resolution, jsKeyName(jsNameFromText(realm->heap, "then")), &then)) {
        PrJsValue error = kJsUndefined;
        if (!takeException(realm, &error))
            return false;
        jsPromiseReject(realm, promise, error);
        return true;
    }
    if (!isCallable(then)) {
        settle(realm, promise, resolution, JsPromiseState_Fulfilled);
        return true;
    }
    jsEnqueueJob(realm->heap, {
        .realm = realm, .fn = thenableJob, .values = {jsCellValue(promise), resolution, then},
    });
    return true;
}

void jsPromiseReject(JsRealm* realm, JsInternalObject* promise, PrJsValue reason) {
    if (promise->magic == JsPromiseState_Pending)
        settle(realm, promise, reason, JsPromiseState_Rejected);
}

void jsPromiseMarkHandled(JsInternalObject* promise) {
    promise->length = 1;
}

bool jsPromiseResolveValue(JsRealm* realm, PrJsValue value, JsInternalObject* PR_NULLABLE* PR_NONNULL out) {
    PrJsValue promise = kJsUndefined;
    if (!promiseResolve(realm, jsCellValue(intrinsicPromise(realm)), value, &promise))
        return false;
    *out = jsAs<JsInternalObject>(jsObjectOf(promise));
    return true;
}

void jsPromiseThen(JsRealm* realm, JsInternalObject* promise, PrJsValue onFulfilled, PrJsValue onRejected) {
    performThen(realm, promise, onFulfilled, onRejected, nullptr);
}

void jsPromiseInit(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    JsObject* prototype = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    realm->promisePrototype = prototype;
    JsNativeObject* constructor = jsNativeCreate(realm, "Promise", 1, promiseConstruct);
    constructor->isConstructor = true;
    realm->promiseConstructor = constructor;
    jsDefineOwn(heap, constructor, jsKeyName(heap->namePrototype), jsCellValue(prototype), 0);
    jsDefineOwn(heap, prototype, jsKeyName(heap->nameConstructor), jsCellValue(constructor), JsPropertyFlag_Hidden);
    jsDefineNamed(realm, realm->global, "Promise", jsCellValue(constructor), JsPropertyFlag_Hidden);
    jsDefineOwn(heap, prototype, jsWellKnownKey(heap, JsWellKnown_ToStringTag),
        jsCellValue(jsStringFromText(heap, "Promise")), JsPropertyFlag_Configurable);
    JsAccessor* species = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
    species->getter = jsCellValue(jsNativeCreate(realm, "get [Symbol.species]", 0, speciesGetter));
    jsDefineOwn(heap, constructor, jsWellKnownKey(heap, JsWellKnown_Species), jsCellValue(species),
        JsPropertyFlag_Configurable | JsPropertyFlag_Accessor);
    method(realm, prototype, "then", 2, promiseThen);
    method(realm, prototype, "catch", 1, promiseCatch);
    method(realm, prototype, "finally", 1, promiseFinally);
    method(realm, constructor, "resolve", 1, promiseResolveStatic);
    method(realm, constructor, "reject", 1, promiseRejectStatic);
    method(realm, constructor, "withResolvers", 0, promiseWithResolvers);
    method(realm, constructor, "try", 1, promiseTry);
    method(realm, constructor, "all", 1, promiseCombinator, Combinator_All);
    method(realm, constructor, "allSettled", 1, promiseCombinator, Combinator_AllSettled);
    method(realm, constructor, "any", 1, promiseCombinator, Combinator_Any);
    method(realm, constructor, "race", 1, promiseCombinator, Combinator_Race);
}

} // namespace pr_impl
