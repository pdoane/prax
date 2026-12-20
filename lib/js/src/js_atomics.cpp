// Atomics: the operations on the elements of an integer typed array that no other agent's access interleaves with. No
// other agent shares a heap's buffers, so a wait ends only by its timeout, and a notify wakes only the promises of
// Atomics.waitAsync, whose timeouts the host runs (PrJsTimeoutFn). An agent that cannot block (prJsHeapSetCanBlock)
// throws for a wait, as a window's main thread does.
//
// ecma262 - https://tc39.es/ecma262/#sec-atomics-object

#include "js/src/js_atomics.h"

#include "pr/float.h"
#include "pr/thread.h"

#include "js/src/js_api.h"
#include "js/src/js_bigint.h"
#include "js/src/js_interp.h"
#include "js/src/js_object.h"
#include "js/src/js_promise.h"
#include "js/src/js_symbol.h"
#include "js/src/js_typed_array.h"

namespace pr_impl {

namespace {

// The operations that read, modify and write an element (ecma262/#sec-atomicreadmodifywrite), by the magic.
enum {
    AtomicOp_Add,
    AtomicOp_And,
    AtomicOp_Exchange,
    AtomicOp_Or,
    AtomicOp_Sub,
    AtomicOp_Xor,
};
typedef uint32_t AtomicOp;

bool result(JsCallInfo* call, PrJsValue value) {
    call->result = value;
    return true;
}

bool typeError(JsRealm* realm, PrStringView message) {
    return jsThrow(realm, PrJsErrorKind_TypeError, message);
}

// ValidateIntegerTypedArray (ecma262/#sec-validateintegertypedarray): a typed array in bounds whose elements are
// integers, and for a wait or a notify, Int32Array's or BigInt64Array's. An operation that writes refuses an immutable
// buffer's.
bool integerArrayOf(JsRealm* realm, PrJsValue value, bool waitable, JsInternalObject** out, bool writes = false) {
    JsObject* object = jsObjectOf(value);
    if (object == nullptr || object->objectClass != JsObjectClass_TypedArray)
        return typeError(realm, "the value is not a typed array");
    JsInternalObject* array = jsAs<JsInternalObject>(object);
    if (jsViewOutOfBounds(array))
        return typeError(realm, "the typed array's buffer is detached or too short for it");
    JsElementType type = array->view->type;
    bool allowed = false;
    if (waitable)
        allowed = type == JsElementType_Int32 || type == JsElementType_BigInt64;
    else
        allowed = (type <= JsElementType_Uint32 && type != JsElementType_Uint8Clamped) || jsElementTypeIsBigInt(type);
    if (!allowed)
        return typeError(realm, "the typed array's elements are not of a type that Atomics reads");
    if (writes && jsViewImmutable(array))
        return typeError(realm, "the typed array's buffer is immutable");
    *out = array;
    return true;
}

// ValidateAtomicAccess (ecma262/#sec-validateatomicaccess): the index of an element of the array, by its length before
// the index's conversion.
bool atomicIndex(JsRealm* realm, const JsInternalObject* array, PrJsValue value, size_t* out) {
    size_t length = jsTypedArrayLength(array);
    double index = 0;
    if (!jsToIndex(realm, value, &index))
        return false;
    if (index >= double(length))
        return jsThrow(realm, PrJsErrorKind_RangeError, "the index is past the typed array's end");
    *out = size_t(index);
    return true;
}

// RevalidateAtomicAccess (ecma262/#sec-revalidateatomicaccess): the conversions of the operands may have detached or
// shrunk the buffer.
bool revalidate(JsRealm* realm, const JsInternalObject* array, size_t index) {
    if (jsViewOutOfBounds(array))
        return typeError(realm, "the typed array's buffer is detached or too short for it");
    if (index >= jsTypedArrayLength(array))
        return jsThrow(realm, PrJsErrorKind_RangeError, "the index is past the typed array's end");
    return true;
}

// The bits of an integer number modulo 2^64, as the element conversions (ecma262/#sec-toint8 and its kin) take them,
// and 0 for an infinity.
uint64_t integerBits(double integer) {
    if (!prF64IsFinite(integer))
        return 0;
    // The remainder is exact, and a negative one is the two's complement of its magnitude.
    double modulo = prF64Fmod(integer, 18446744073709551616.0);
    uint64_t magnitude = uint64_t(modulo < 0 ? -modulo : modulo);
    return modulo < 0 ? 0 - magnitude : magnitude;
}

// An operand converted to the array's content type, as the operation returns it: ToBigInt for a BigInt type, and
// ToIntegerOrInfinity for the others, with its bits.
bool operandOf(JsRealm* realm, JsElementType type, PrJsValue value, PrJsValue* converted, uint64_t* bits) {
    if (jsElementTypeIsBigInt(type)) {
        if (!jsToBigInt(realm, value, converted))
            return false;
        *bits = jsBigIntToUint64(*converted);
        return true;
    }
    double number = 0;
    if (!jsToNumber(realm, value, &number))
        return false;
    double integer = jsToIntegerOrInfinity(number) + 0.0;
    *converted = jsNumber(integer);
    *bits = integerBits(integer);
    return true;
}

// The element's bits, zero-extended, in the platform's order.
uint64_t readBits(const uint8_t* at, uint32_t size) {
    uint64_t bits = 0;
    prMemCopy(&bits, at, size);
    return bits;
}

void writeBits(uint8_t* at, uint32_t size, uint64_t bits) {
    prMemCopy(at, &bits, size);
}

// Atomics.add (ecma262/#sec-atomics.add), and (ecma262/#sec-atomics.and), exchange (ecma262/#sec-atomics.exchange), or
// (ecma262/#sec-atomics.or), sub (ecma262/#sec-atomics.sub) and xor (ecma262/#sec-atomics.xor), by the magic: the
// AtomicOp. Each returns the element as it was.
bool atomicsModify(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    size_t index = 0;
    PrJsValue converted = kJsUndefined;
    uint64_t operand = 0;
    if (!integerArrayOf(realm, jsArg(call, 0), false, &array, true) || !atomicIndex(realm, array, jsArg(call, 1), &index) ||
            !operandOf(realm, array->view->type, jsArg(call, 2), &converted, &operand) || !revalidate(realm, array, index))
        return false;
    PrJsValue old = jsTypedArrayGet(call->heap, array, double(index));
    uint8_t* at = jsTypedArrayElement(array, index);
    uint32_t size = jsTypedArrayElementSize(array);
    uint64_t bits = readBits(at, size);
    switch (AtomicOp(call->callee->magic)) {
        case AtomicOp_Add:
            bits += operand;
            break;
        case AtomicOp_And:
            bits &= operand;
            break;
        case AtomicOp_Exchange:
            bits = operand;
            break;
        case AtomicOp_Or:
            bits |= operand;
            break;
        case AtomicOp_Sub:
            bits -= operand;
            break;
        default:
            bits ^= operand;
            break;
    }
    writeBits(at, size, bits);
    return result(call, old);
}

// Atomics.load (ecma262/#sec-atomics.load).
bool atomicsLoad(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    size_t index = 0;
    if (!integerArrayOf(realm, jsArg(call, 0), false, &array) || !atomicIndex(realm, array, jsArg(call, 1), &index) ||
            !revalidate(realm, array, index))
        return false;
    return result(call, jsTypedArrayGet(call->heap, array, double(index)));
}

// Atomics.store (ecma262/#sec-atomics.store): writes the operand, which it returns as it converted it.
bool atomicsStore(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    size_t index = 0;
    PrJsValue converted = kJsUndefined;
    uint64_t bits = 0;
    if (!integerArrayOf(realm, jsArg(call, 0), false, &array, true) || !atomicIndex(realm, array, jsArg(call, 1), &index) ||
            !operandOf(realm, array->view->type, jsArg(call, 2), &converted, &bits) || !revalidate(realm, array, index))
        return false;
    writeBits(jsTypedArrayElement(array, index), jsTypedArrayElementSize(array), bits);
    return result(call, converted);
}

// Atomics.compareExchange (ecma262/#sec-atomics.compareexchange): writes the replacement if the element's bytes are the
// expected value's, and returns the element as it was.
bool atomicsCompareExchange(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    size_t index = 0;
    PrJsValue converted = kJsUndefined;
    uint64_t expected = 0;
    uint64_t replacement = 0;
    if (!integerArrayOf(realm, jsArg(call, 0), false, &array, true) || !atomicIndex(realm, array, jsArg(call, 1), &index))
        return false;
    JsElementType type = array->view->type;
    if (!operandOf(realm, type, jsArg(call, 2), &converted, &expected) ||
            !operandOf(realm, type, jsArg(call, 3), &converted, &replacement) || !revalidate(realm, array, index))
        return false;
    PrJsValue old = jsTypedArrayGet(call->heap, array, double(index));
    uint8_t* at = jsTypedArrayElement(array, index);
    uint32_t size = jsTypedArrayElementSize(array);
    uint64_t mask = size == 8 ? ~uint64_t(0) : (uint64_t(1) << (size * 8)) - 1;
    if (readBits(at, size) == (expected & mask))
        writeBits(at, size, replacement);
    return result(call, old);
}

// Atomics.isLockFree (ecma262/#sec-atomics.islockfree): whether accesses of a size, in bytes, are lock-free, as those
// of each integer size are here.
bool atomicsIsLockFree(JsCallInfo* call) {
    double size = 0;
    if (!jsToNumber(call->realm, jsArg(call, 0), &size))
        return false;
    size = jsToIntegerOrInfinity(size);
    return result(call, jsBool(size == 1 || size == 2 || size == 4 || size == 8));
}

// The arguments of a wait (ecma262/#sec-dowait): the element, by its shared buffer and its byte index there, whether it
// holds the value that it is expected to, and the timeout in milliseconds, which NaN makes infinite.
struct Wait {
    JsInternalObject* buffer;
    size_t byteIndex;
    bool equal;
    double timeout;
};

bool readWait(JsCallInfo* call, Wait* out) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    if (!integerArrayOf(realm, jsArg(call, 0), true, &array))
        return false;
    if (!jsAs<JsInternalObject>(array->target)->arrayBuffer->shared)
        return typeError(realm, "Atomics waits on a SharedArrayBuffer");
    size_t index = 0;
    if (!atomicIndex(realm, array, jsArg(call, 1), &index))
        return false;
    uint64_t expected = 0;
    if (array->view->type == JsElementType_BigInt64) {
        PrJsValue converted = kJsUndefined;
        if (!jsToBigInt(realm, jsArg(call, 2), &converted))
            return false;
        expected = jsBigIntToUint64(converted);
    } else {
        int32_t value = 0;
        if (!jsToInt32(realm, jsArg(call, 2), &value))
            return false;
        expected = uint32_t(value);
    }
    double timeout = 0;
    if (!jsToNumber(realm, jsArg(call, 3), &timeout))
        return false;
    if (timeout != timeout)
        timeout = kPrF64Infinity;
    if (timeout < 0)
        timeout = 0;
    const uint8_t* address = jsTypedArrayElement(array, index);
    *out = {
        .buffer = jsAs<JsInternalObject>(array->target),
        .byteIndex = size_t(address - jsAs<JsInternalObject>(array->target)->arrayBuffer->data),
        .equal = readBits(address, jsTypedArrayElementSize(array)) == expected,
        .timeout = timeout,
    };
    return true;
}

// Atomics.wait (ecma262/#sec-atomics.wait): DoWait (ecma262/#sec-dowait) of an agent that no other agent notifies:
// "not-equal" if the element is not the value, and otherwise "timed-out" once the timeout passes.
bool atomicsWait(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    Wait wait = {};
    if (!readWait(call, &wait))
        return false;
    double timeout = wait.timeout;
    if (!call->heap->canBlock)
        return typeError(realm, "this agent cannot suspend");
    if (!wait.equal)
        return result(call, jsCellValue(jsStringFromText(call->heap, "not-equal")));
    // No agent can notify this one, so a wait without a timeout never ends.
    if (timeout == kPrF64Infinity)
        return typeError(realm, "no agent can notify this wait");
    prThreadSleep(timeout);
    return result(call, jsCellValue(jsStringFromText(call->heap, "timed-out")));
}

// The result of Atomics.waitAsync: whether it waits, and its outcome, or the promise of it.
PrJsValue waitResult(JsRealm* realm, bool async, PrJsValue value) {
    JsObject* object = jsObjectCreate(realm->heap, realm->objectPrototype, JsObjectClass_Plain);
    jsCreateDataProperty(realm, object, jsKeyName(jsNameFromText(realm->heap, "async")), jsBool(async));
    jsCreateDataProperty(realm, object, jsKeyName(jsNameFromText(realm->heap, "value")), value);
    return jsCellValue(object);
}

// The job that settles a waiter's promise with the outcome that its values hold (EnqueueResolveInAgentJob).
bool settleJob(JsRealm* realm, const JsJob* job) {
    return jsPromiseResolve(realm, jsAs<JsInternalObject>(jsObjectOf(job->values[0])), job->values[1]);
}

// Removes the waiter at `index` of the heap's, and queues the job that settles its promise with `outcome`.
void settleWaiter(JsHeap* heap, uint32_t index, PrStringView outcome) {
    JsAsyncWaiter waiter = heap->asyncWaiters.data[index];
    heap->asyncWaiters.erase(index);
    jsEnqueueJob(heap, {
        .realm = waiter.realm,
        .fn = settleJob,
        .values = {jsCellValue(waiter.promise), jsCellValue(jsStringFromText(heap, outcome))},
        .kind = PrJsJobKind_Generic,
    });
}

// Atomics.waitAsync (ecma262/#sec-atomics.waitasync): DoWait in async mode, which returns at once: {async: false} with
// "not-equal" or, for no time to wait, "timed-out", or {async: true} with the promise of "ok" for a notify, or of
// "timed-out" once the host runs its timeout.
bool atomicsWaitAsync(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    Wait wait = {};
    if (!readWait(call, &wait))
        return false;
    if (!wait.equal)
        return result(call, waitResult(realm, false, jsCellValue(jsStringFromText(heap, "not-equal"))));
    if (wait.timeout == 0)
        return result(call, waitResult(realm, false, jsCellValue(jsStringFromText(heap, "timed-out"))));
    JsInternalObject* promise = jsPromiseCreate(realm);
    uint64_t timeout = 0;
    if (wait.timeout != kPrF64Infinity && heap->timeoutFn != nullptr)
        timeout = ++heap->nextTimeout;
    heap->asyncWaiters.push({
        .buffer = wait.buffer,
        .byteIndex = wait.byteIndex,
        .promise = promise,
        .realm = realm,
        .timeout = timeout,
    });
    if (timeout != 0)
        heap->timeoutFn(heap->timeoutContext, static_cast<PrJsRealm*>(realm), timeout, wait.timeout);
    return result(call, waitResult(realm, true, jsCellValue(promise)));
}

// Atomics.notify (ecma262/#sec-atomics.notify): wakes the waiters of the element, at most `count` of them in the order
// that they began to wait, which are only those of Atomics.waitAsync, as no agent waits with Atomics.wait, and returns
// how many it woke.
bool atomicsNotify(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    JsInternalObject* array = nullptr;
    size_t index = 0;
    if (!integerArrayOf(realm, jsArg(call, 0), true, &array) || !atomicIndex(realm, array, jsArg(call, 1), &index))
        return false;
    double count = kPrF64Infinity;
    if (!jsIsUndefined(jsArg(call, 2))) {
        if (!jsToNumber(realm, jsArg(call, 2), &count))
            return false;
        count = jsToIntegerOrInfinity(count);
        if (count < 0)
            count = 0;
    }
    // A notify of a buffer that is not shared wakes no waiter, as no waiter waits on one.
    if (!jsAs<JsInternalObject>(array->target)->arrayBuffer->shared)
        return result(call, jsNumber(0));
    JsInternalObject* buffer = jsAs<JsInternalObject>(array->target);
    size_t byteIndex = size_t(jsTypedArrayElement(array, index) - buffer->arrayBuffer->data);
    double woken = 0;
    for (uint32_t i = 0; i < heap->asyncWaiters.count && woken < count;) {
        const JsAsyncWaiter& waiter = heap->asyncWaiters.data[i];
        if (waiter.buffer != buffer || waiter.byteIndex != byteIndex) {
            ++i;
            continue;
        }
        settleWaiter(heap, i, "ok");
        ++woken;
    }
    return result(call, jsNumber(woken));
}

// Atomics.pause (ecma262/#sec-atomics.pause): a hint that the agent spins, whose argument, if any, is an integral
// number.
bool atomicsPause(JsCallInfo* call) {
    PrJsValue iterations = jsArg(call, 0);
    if (!jsIsUndefined(iterations)) {
        double count = jsIsNumber(iterations) ? jsNumberOf(iterations) : 0.5;
        if (!jsIsNumber(iterations) || !prF64IsFinite(count) || count != jsToIntegerOrInfinity(count))
            return typeError(call->realm, "Atomics.pause takes an integral number");
    }
    return result(call, kJsUndefined);
}

JsNativeObject* method(JsRealm* realm, JsObject* target, PrStringView name, uint32_t length, JsNativeFn fn,
        uint32_t magic = 0) {
    JsNativeObject* function = jsNativeCreate(realm, name, length, fn, magic);
    jsDefineNamed(realm, target, name, jsCellValue(function), JsPropertyFlag_Hidden);
    return function;
}

} // namespace

void jsAtomicsInit(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    JsObject* atomics = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    jsDefineNamed(realm, realm->global, "Atomics", jsCellValue(atomics), JsPropertyFlag_Hidden);
    jsDefineOwn(heap, atomics, jsWellKnownKey(heap, JsWellKnown_ToStringTag),
        jsCellValue(jsStringFromText(heap, "Atomics")), JsPropertyFlag_Configurable);
    method(realm, atomics, "add", 3, atomicsModify, AtomicOp_Add);
    method(realm, atomics, "and", 3, atomicsModify, AtomicOp_And);
    method(realm, atomics, "compareExchange", 4, atomicsCompareExchange);
    method(realm, atomics, "exchange", 3, atomicsModify, AtomicOp_Exchange);
    method(realm, atomics, "isLockFree", 1, atomicsIsLockFree);
    method(realm, atomics, "load", 2, atomicsLoad);
    method(realm, atomics, "notify", 3, atomicsNotify);
    method(realm, atomics, "or", 3, atomicsModify, AtomicOp_Or);
    method(realm, atomics, "pause", 0, atomicsPause);
    method(realm, atomics, "store", 3, atomicsStore);
    method(realm, atomics, "sub", 3, atomicsModify, AtomicOp_Sub);
    method(realm, atomics, "wait", 4, atomicsWait);
    method(realm, atomics, "waitAsync", 4, atomicsWaitAsync);
    method(realm, atomics, "xor", 3, atomicsModify, AtomicOp_Xor);
}

void jsAtomicsTimeout(JsHeap* heap, uint64_t timeout) {
    for (uint32_t i = 0; i < heap->asyncWaiters.count; ++i) {
        if (heap->asyncWaiters.data[i].timeout == timeout) {
            settleWaiter(heap, i, "timed-out");
            return;
        }
    }
}

} // namespace pr_impl
