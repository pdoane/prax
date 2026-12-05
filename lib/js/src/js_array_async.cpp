// Array.fromAsync as a machine of the awaits that its steps take: each resumes it with what it awaited, until the array
// is whole or a step throws, which rejects the promise that it returned.

#include "js/src/js_array_async.h"

#include "pr/integer.h"

#include "js/src/js_builtins.h"
#include "js/src/js_generator.h"
#include "js/src/js_interp.h"
#include "js/src/js_iterator.h"
#include "js/src/js_object.h"
#include "js/src/js_promise.h"
#include "js/src/js_symbol.h"

namespace pr_impl {

namespace {

// The largest index of an array-like object, 2^53 - 1, which an iterator's values count up to.
constexpr double kMaxIndex = 9007199254740991.0;

// A fromAsync's state: the array that it fills in `target`, the iterator or the array-like object in `primitive`, its
// flags in `magic`, and these values in `elements`.
enum {
    Slot_Next,          // the iterator's next method
    Slot_Map,           // the mapping function, or undefined
    Slot_This,          // the mapping function's this
    Slot_Promise,       // the promise that the steps settle
    Slot_Error,         // the error that a close of the iterator rejects with
    Slot_Index,         // k, the index of the next value
    Slot_Length,        // an array-like object's length
    Slot_Count,
};
typedef uint32_t Slot;

enum {
    Flag_Mapping = 1 << 0,  // a mapping function maps each value
    Flag_Iterator = 1 << 1, // the values are an iterator's, not an array-like object's
};
typedef uint32_t Flag;

// What an await resumes the steps with, in the magic of its handlers, with the bit above set for a rejection.
enum {
    Resume_Next,        // the iterator's result
    Resume_Mapped,      // the mapping function's result for a value
    Resume_Value,       // an array-like object's value
    Resume_Closed,      // the result of the iterator's return, after which the promise rejects with the error
};
typedef uint32_t Resume;

constexpr uint32_t kRejected = 1u << 8;

JsInternalObject* promiseOf(JsInternalObject* state) {
    return jsAs<JsInternalObject>(jsObjectOf(state->elements.data[Slot_Promise]));
}

double indexOf(const JsInternalObject* state) {
    return jsNumberOf(state->elements.data[Slot_Index]);
}

// The key of index `k` of an array-like object, an index past an array's too.
JsKey keyOf(JsHeap* heap, double k) {
    if (k < 4294967295.0)
        return jsKeyIndex(uint32_t(k));
    char digits[kPrU64TextMaxBytes];
    return jsKeyOf(heap, jsStringFromText(heap, {digits, prU64FormatDecimal(uint64_t(k), digits)}));
}

// Rejects the promise with the pending exception, unless it stops script, which goes on past the steps. Returns false
// only then.
bool rejectPending(JsRealm* realm, JsInternalObject* state) {
    JsHeap* heap = realm->heap;
    if (heap->terminating)
        return false;
    jsPromiseReject(realm, promiseOf(state), jsExceptionTake(heap));
    return true;
}

// Await (ecma262/#await) of `value`: the handlers of `resume` take what it settles with.
bool awaitValue(JsRealm* realm, JsInternalObject* state, PrJsValue value, Resume resume);

// AsyncIteratorClose (ecma262/#sec-asynciteratorclose) of a throw completion of the pending exception: the iterator's
// return is called and its result awaited, and the promise then rejects with the error, whatever return did.
bool closeIterator(JsRealm* realm, JsInternalObject* state) {
    JsHeap* heap = realm->heap;
    if (heap->terminating)
        return false;
    PrJsValue error = jsExceptionTake(heap);
    jsWriteBarrier(state);
    state->elements.data[Slot_Error] = error;
    PrJsValue method = kJsUndefined;
    PrJsValue returned = kJsUndefined;
    bool called = jsGetMethod(realm, state->primitive, jsKeyName(jsNameFromText(heap, "return")), &method) &&
        !jsIsUndefined(method) && jsCall(realm, method, state->primitive, nullptr, 0, &returned) &&
        awaitValue(realm, state, returned, Resume_Closed);
    if (called)
        return true;
    // A return that is missing or throws leaves the error to reject with.
    if (heap->terminating)
        return false;
    heap->exception = kJsUndefined;
    heap->hasException = false;
    jsPromiseReject(realm, promiseOf(state), error);
    return true;
}

// The steps' handling of an abrupt completion: an iterator's closes, and any other rejects.
bool fail(JsRealm* realm, JsInternalObject* state) {
    return (state->magic & Flag_Iterator) != 0 ? closeIterator(realm, state) : rejectPending(realm, state);
}

// Sets the array's length to `length` and fulfills the promise with it.
bool finish(JsRealm* realm, JsInternalObject* state, double length) {
    if (!jsSet(realm, jsCellValue(state->target), jsKeyName(realm->heap->nameLength), jsNumber(length), true))
        return rejectPending(realm, state);
    return jsPromiseResolve(realm, promiseOf(state), jsCellValue(state->target)) || rejectPending(realm, state);
}

// Takes the next value: calls the iterator's next, or reads the array-like object's element, and awaits it.
bool step(JsRealm* realm, JsInternalObject* state) {
    double k = indexOf(state);
    PrJsValue value = kJsUndefined;
    if ((state->magic & Flag_Iterator) != 0) {
        if (k >= kMaxIndex) {
            jsThrow(realm, PrJsErrorKind_TypeError, "fromAsync's iterator gives more values than an array holds");
            return closeIterator(realm, state);
        }
        if (!jsCall(realm, state->elements.data[Slot_Next], state->primitive, nullptr, 0, &value))
            return rejectPending(realm, state);
        return awaitValue(realm, state, value, Resume_Next) || rejectPending(realm, state);
    }
    if (k >= jsNumberOf(state->elements.data[Slot_Length]))
        return finish(realm, state, k);
    if (!jsGet(realm, state->primitive, keyOf(realm->heap, k), &value))
        return rejectPending(realm, state);
    return awaitValue(realm, state, value, Resume_Value) || rejectPending(realm, state);
}

// CreateDataPropertyOrThrow (ecma262/#sec-createdatapropertyorthrow) of the value at k, and the next step.
bool store(JsRealm* realm, JsInternalObject* state, PrJsValue value) {
    double k = indexOf(state);
    JsObject* array = state->target;
    if (!jsCreateDataProperty(realm, array, keyOf(realm->heap, k), value))
        return fail(realm, state);
    jsWriteBarrier(state);
    state->elements.data[Slot_Index] = jsNumber(k + 1);
    return step(realm, state);
}

// Calls the mapping function with a value and its index and awaits what it returns, or stores the value itself.
bool map(JsRealm* realm, JsInternalObject* state, PrJsValue value) {
    if ((state->magic & Flag_Mapping) == 0)
        return store(realm, state, value);
    PrJsValue args[2] = {value, state->elements.data[Slot_Index]};
    PrJsValue mapped = kJsUndefined;
    if (!jsCall(realm, state->elements.data[Slot_Map], state->elements.data[Slot_This], args, 2, &mapped) ||
            !awaitValue(realm, state, mapped, Resume_Mapped))
        return fail(realm, state);
    return true;
}

// The handlers of an await, by the magic: a Resume, and kRejected for a rejection.
bool fromAsyncResume(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    JsInternalObject* state = jsAs<JsInternalObject>(call->callee->target);
    Resume resume = call->callee->magic & 0xff;
    bool rejected = (call->callee->magic & kRejected) != 0;
    PrJsValue value = jsArg(call, 0);
    call->result = kJsUndefined;
    if (resume == Resume_Closed) {
        jsPromiseReject(realm, promiseOf(state), state->elements.data[Slot_Error]);
        return true;
    }
    if (rejected) {
        // A rejected value or mapping of an iterator's closes it, and a rejected next result or array-like value
        // rejects.
        jsThrowValue(heap, value);
        return resume == Resume_Mapped ? fail(realm, state) : rejectPending(realm, state);
    }
    if (resume == Resume_Value)
        return map(realm, state, value);
    if (resume == Resume_Mapped)
        return store(realm, state, value);
    // IteratorComplete (ecma262/#sec-iteratorcomplete) and IteratorValue (ecma262/#sec-iteratorvalue) of the result.
    if (jsObjectOf(value) == nullptr) {
        jsThrow(realm, PrJsErrorKind_TypeError, "the iterator's result is not an object");
        return rejectPending(realm, state);
    }
    PrJsValue done = kJsUndefined;
    if (!jsGet(realm, value, jsKeyName(heap->nameDone), &done))
        return rejectPending(realm, state);
    if (jsToBoolean(done))
        return finish(realm, state, indexOf(state));
    PrJsValue next = kJsUndefined;
    if (!jsGet(realm, value, jsKeyName(heap->nameValue), &next))
        return rejectPending(realm, state);
    return map(realm, state, next);
}

bool awaitValue(JsRealm* realm, JsInternalObject* state, PrJsValue value, Resume resume) {
    JsInternalObject* promise = nullptr;
    if (!jsPromiseResolveValue(realm, value, &promise))
        return false;
    JsNativeObject* onFulfilled = jsNativeCreate(realm, "", 1, fromAsyncResume, resume);
    JsNativeObject* onRejected = jsNativeCreate(realm, "", 1, fromAsyncResume, resume | kRejected);
    onFulfilled->target = state;
    onRejected->target = state;
    jsPromiseThen(realm, promise, jsCellValue(onFulfilled), jsCellValue(onRejected));
    return true;
}

// Array.fromAsync (tc39/proposal-array-from-async): the steps run as an async function's do, up to their first await,
// and the promise settles once they end.
bool arrayFromAsync(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    PrJsValue items = jsArg(call, 0);
    PrJsValue mapfn = jsArg(call, 1);
    JsInternalObject* promise = jsPromiseCreate(realm);
    call->result = jsCellValue(promise);
    JsInternalObject* state = jsObjectCreateAs<JsInternalObject>(heap, nullptr, JsObjectClass_Record);
    state->elements.resize(Slot_Count);
    for (uint32_t i = 0; i < Slot_Count; ++i)
        state->elements.data[i] = kJsUndefined;
    state->elements.data[Slot_Promise] = jsCellValue(promise);
    state->elements.data[Slot_Map] = mapfn;
    state->elements.data[Slot_This] = jsArg(call, 2);
    state->elements.data[Slot_Index] = jsNumber(0);
    if (!jsIsUndefined(mapfn)) {
        JsObject* function = jsObjectOf(mapfn);
        if (function == nullptr || !jsIsCallable(function)) {
            jsThrow(realm, PrJsErrorKind_TypeError, "fromAsync's mapping function is not a function");
            return rejectPending(realm, state);
        }
        state->magic |= Flag_Mapping;
    }
    PrJsValue method = kJsUndefined;
    if (!jsGetMethod(realm, items, jsWellKnownKey(heap, JsWellKnown_AsyncIterator), &method))
        return rejectPending(realm, state);
    bool async = !jsIsUndefined(method);
    if (!async && !jsGetMethod(realm, items, jsWellKnownKey(heap, JsWellKnown_Iterator), &method))
        return rejectPending(realm, state);
    PrJsValue constructor = call->receiver;
    PrJsValue made = kJsUndefined;
    if (!jsIsUndefined(method)) {
        JsIteratorRecord iterator = {};
        if (!jsGetIteratorFromMethod(realm, items, method, &iterator) ||
                (!async && !jsCreateAsyncFromSyncIterator(realm, iterator, &iterator)))
            return rejectPending(realm, state);
        if (jsIsConstructor(constructor) && !jsConstruct(realm, constructor, nullptr, 0, constructor, &made))
            return rejectPending(realm, state);
        // Script ran since the state was made, so it may be marked already.
        jsWriteBarrier(state);
        state->magic |= Flag_Iterator;
        state->primitive = iterator.iterator;
        state->elements.data[Slot_Next] = iterator.next;
    } else {
        // An array-like object: neither iterable, its elements up to its length.
        JsObject* arrayLike = nullptr;
        uint64_t length = 0;
        if (!jsToObject(realm, items, &arrayLike) || !jsLengthOfArrayLike(realm, arrayLike, &length))
            return rejectPending(realm, state);
        PrJsValue argument = jsNumber(double(length));
        if (jsIsConstructor(constructor) && !jsConstruct(realm, constructor, &argument, 1, constructor, &made))
            return rejectPending(realm, state);
        if (!jsIsConstructor(constructor) && length > 4294967295u) {
            jsThrow(realm, PrJsErrorKind_RangeError, "invalid array length");
            return rejectPending(realm, state);
        }
        if (!jsIsConstructor(constructor))
            made = jsCellValue(jsArrayCreate(heap, realm, uint32_t(length)));
        jsWriteBarrier(state);
        state->primitive = jsCellValue(arrayLike);
        state->elements.data[Slot_Length] = argument;
    }
    if (jsIsUndefined(made))
        made = jsCellValue(jsArrayCreate(heap, realm, 0));
    JsObject* array = jsObjectOf(made);
    if (array == nullptr) {
        jsThrow(realm, PrJsErrorKind_TypeError, "the constructor made no object");
        return rejectPending(realm, state);
    }
    jsWriteBarrier(state);
    state->target = array;
    return step(realm, state);
}

} // namespace

void jsArrayAsyncInit(JsRealm* realm, JsObject* arrayConstructor) {
    JsNativeObject* fromAsync = jsNativeCreate(realm, "fromAsync", 1, arrayFromAsync);
    jsDefineNamed(realm, arrayConstructor, "fromAsync", jsCellValue(fromAsync), JsPropertyFlag_Hidden);
}

} // namespace pr_impl
