// Iterator helpers: the Iterator constructor, Iterator.from, concat, zip and zipKeyed, and the methods of
// Iterator.prototype. A helper that a method returns runs as a generator whose closure the specification gives, here a
// state machine of its kind: its JsHelperKind and JsHelperFlags in `magic`, its JsHelperState in `length`, its counter
// in `primitive`, and in `elements` the records that its kind lays out (HelperSlot).
//
// ecma262 - https://tc39.es/ecma262/#sec-iterator-objects
// tc39/proposal-iterator-sequencing - https://tc39.es/proposal-iterator-sequencing/
// tc39/proposal-joint-iteration - https://tc39.es/proposal-joint-iteration/
// tc39/proposal-iterator-chunking - https://tc39.es/proposal-iterator-chunking/
// tc39/proposal-iterator-includes - https://tc39.es/proposal-iterator-includes/
// tc39/proposal-iterator-join - https://tc39.es/proposal-iterator-join/

#include "js/src/js_iterator_helpers.h"

#include "js/src/js_interp.h"
#include "js/src/js_iterator.h"
#include "js/src/js_object.h"
#include "js/src/js_symbol.h"

namespace pr_impl {

namespace {

// The closure that a helper runs.
enum {
    JsHelperKind_Map,
    JsHelperKind_Filter,
    JsHelperKind_Take,
    JsHelperKind_Drop,
    JsHelperKind_FlatMap,
    JsHelperKind_Chunks,
    JsHelperKind_Windows,
    JsHelperKind_Concat,
    JsHelperKind_Zip,
};
typedef uint32_t JsHelperKind;

// What a helper knows besides its kind, in the bits of `magic` above it.
enum {
    JsHelperFlag_Exhausted = 1 << 8,    // the underlying iterator is done, and a last chunk or window may remain
    JsHelperFlag_Inner = 1 << 9,        // flatMap's or concat's inner iterator is open
    JsHelperFlag_Partial = 1 << 10,     // windows' undersized is "allow-partial"
    JsHelperFlag_Keyed = 1 << 11,       // zip's results are objects of its keys
    JsHelperFlag_Dropped = 1 << 12,     // drop has skipped what it drops
};
typedef uint32_t JsHelperFlags;
constexpr uint32_t kHelperKindMask = 0xff;

// zip's mode, in the bits of `magic` above its flags.
enum {
    JsZipMode_Shortest,
    JsZipMode_Longest,
    JsZipMode_Strict,
};
typedef uint32_t JsZipMode;
constexpr uint32_t kZipModeShift = 16;

// The states of a generator (ecma262/#sec-properties-of-generator-instances), in `length`.
enum {
    JsHelperState_SuspendedStart,
    JsHelperState_SuspendedYield,
    JsHelperState_Executing,
    JsHelperState_Completed,
};
typedef uint32_t JsHelperState;

// The layout of a helper's `elements`. Every kind but concat and zip iterates the underlying iterator; flatMap's inner
// iterator and concat's current one follow it; a chunk's or window's buffer is the rest. Concat's items are pairs of an
// iterable and its method from ConcatItems on. zip's iterators are records of ZipRecord values from ZipFirst on.
enum {
    HelperSlot_Iterator,
    HelperSlot_Next,
    HelperSlot_Argument,                // the mapper or predicate, or take's, drop's, chunks' or windows' number
    HelperSlot_InnerIterator,
    HelperSlot_InnerNext,
    HelperSlot_Buffer,
    HelperSlot_ConcatItems = HelperSlot_Buffer,
    HelperSlot_ZipFirst = 0,
};
typedef uint32_t HelperSlot;

// The values of each of zip's iterators.
enum {
    ZipRecord_Iterator,                 // undefined once longest mode pads for it
    ZipRecord_Next,
    ZipRecord_Padding,
    ZipRecord_Open,                     // whether openIters holds it
    ZipRecord_Key,                      // zipKeyed's key of it
    ZipRecord_Count,
};
typedef uint32_t ZipRecord;

bool result(JsCallInfo* call, PrJsValue value) {
    call->result = value;
    return true;
}

JsKey nameKey(JsHeap* heap, PrStringView name) {
    return jsKeyName(jsNameFromText(heap, name));
}

JsNativeObject* method(JsRealm* realm, JsObject* target, PrStringView name, uint32_t length, JsNativeFn fn,
        uint32_t magic = 0) {
    JsNativeObject* function = jsNativeCreate(realm, name, length, fn, magic);
    jsDefineNamed(realm, target, name, jsCellValue(function), JsPropertyFlag_Hidden);
    return function;
}

bool typeError(JsRealm* realm, PrStringView message) {
    return jsThrow(realm, PrJsErrorKind_TypeError, message);
}

// GetIteratorDirect (ecma262/#sec-getiteratordirect): the object as an iterator, and its next.
bool iteratorDirect(JsRealm* realm, PrJsValue object, JsIteratorRecord* out) {
    out->iterator = object;
    return jsGet(realm, object, jsKeyName(realm->heap->nameNext), &out->next);
}

// GetIteratorFlattenable (ecma262/#sec-getiteratorflattenable): an object's iterator, or the object itself if it has
// none, and a string's iterator if `strings`.
bool iteratorFlattenable(JsRealm* realm, PrJsValue value, bool strings, JsIteratorRecord* out) {
    if (jsObjectOf(value) == nullptr && !(strings && jsStringOf(value) != nullptr))
        return typeError(realm, "the value is not an iterator or an iterable object");
    PrJsValue method = kJsUndefined;
    if (!jsGetMethod(realm, value, jsWellKnownKey(realm->heap, JsWellKnown_Iterator), &method))
        return false;
    PrJsValue iterator = value;
    if (!jsIsUndefined(method) && !jsCall(realm, method, value, nullptr, 0, &iterator))
        return false;
    if (jsObjectOf(iterator) == nullptr)
        return typeError(realm, "the iterator is not an object");
    return iteratorDirect(realm, iterator, out);
}

// IfAbruptCloseIterator (ecma262/#sec-ifabruptcloseiterator) of the exception that is pending: closes the iterator,
// whose errors are lost, and returns false.
bool closeAbruptly(JsRealm* realm, PrJsValue iterator) {
    jsIteratorCloseQuietly(realm, iterator);
    return false;
}

// Throws `kind` with `message`, and closes the receiver as an argument's validation does.
bool refuseArgument(JsRealm* realm, PrJsValue iterator, PrJsErrorKind kind, PrStringView message) {
    jsThrow(realm, kind, message);
    return closeAbruptly(realm, iterator);
}

// The receiver as an object, or a TypeError.
bool thisObject(JsCallInfo* call) {
    return jsObjectOf(call->receiver) != nullptr || typeError(call->realm, "the receiver is not an object");
}

// A callable argument, or a TypeError that closes the receiver.
bool callableArgument(JsCallInfo* call, uint32_t index) {
    JsObject* function = jsObjectOf(jsArg(call, index));
    if (function != nullptr && jsIsCallable(function))
        return true;
    return refuseArgument(call->realm, call->receiver, PrJsErrorKind_TypeError, "the argument is not a function");
}

// A count that take and drop read: a number that is not NaN, whose integer part is from 0 to 2^53 - 1, or infinity.
// Closes the receiver for what it refuses.
bool limitArgument(JsCallInfo* call, double* out) {
    JsRealm* realm = call->realm;
    double number = 0;
    if (!jsToNumber(realm, jsArg(call, 0), &number))
        return closeAbruptly(realm, call->receiver);
    if (number != number)
        return refuseArgument(realm, call->receiver, PrJsErrorKind_RangeError, "the limit is NaN");
    *out = jsToIntegerOrInfinity(number);
    if (*out < 0 || (*out > 9007199254740991.0 && *out != kPrF64Infinity))
        return refuseArgument(realm, call->receiver, PrJsErrorKind_RangeError, "the limit is out of range");
    return true;
}

// Returns true if the value is an integral Number: one that is finite, with no fraction.
bool isIntegralNumber(PrJsValue value) {
    if (!jsIsNumber(value))
        return false;
    double number = jsNumberOf(value);
    return number == number && number != kPrF64Infinity && number != -kPrF64Infinity &&
        number == jsToIntegerOrInfinity(number);
}

// A size that chunks and windows read: an integral number from 1 to 2^32 - 1, without coercion. Closes the receiver for
// what it refuses.
bool sizeArgument(JsCallInfo* call, double* out) {
    PrJsValue value = jsArg(call, 0);
    if (!isIntegralNumber(value))
        return refuseArgument(call->realm, call->receiver, PrJsErrorKind_TypeError, "the size is not an integer");
    double size = jsNumberOf(value);
    if (size < 1 || size > 4294967295.0)
        return refuseArgument(call->realm, call->receiver, PrJsErrorKind_RangeError, "the size is out of range");
    *out = size;
    return true;
}

JsInternalObject* helperCreate(JsRealm* realm, JsHelperKind kind) {
    JsInternalObject* helper = jsObjectCreateAs<JsInternalObject>(realm->heap, realm->iteratorHelperPrototype,
        JsObjectClass_IteratorHelper);
    helper->magic = kind;
    helper->length = JsHelperState_SuspendedStart;
    helper->primitive = jsNumber(0);
    return helper;
}

// A helper of the underlying iterator `record` with `argument`, as most of Iterator.prototype's methods make.
JsInternalObject* helperOf(JsRealm* realm, JsHelperKind kind, const JsIteratorRecord& record, PrJsValue argument) {
    JsInternalObject* helper = helperCreate(realm, kind);
    helper->elements.resize(HelperSlot_Buffer);
    for (uint32_t i = 0; i < HelperSlot_Buffer; ++i)
        helper->elements.data[i] = kJsUndefined;
    helper->elements.data[HelperSlot_Iterator] = record.iterator;
    helper->elements.data[HelperSlot_Next] = record.next;
    helper->elements.data[HelperSlot_Argument] = argument;
    return helper;
}

JsHelperKind kindOf(const JsInternalObject* helper) {
    return helper->magic & kHelperKindMask;
}

bool has(const JsInternalObject* helper, uint32_t flag) {
    return (helper->magic & flag) != 0;
}

void setFlag(JsInternalObject* helper, uint32_t flag, bool on) {
    helper->magic = on ? helper->magic | flag : helper->magic & ~flag;
}

void setSlot(JsInternalObject* helper, uint32_t slot, PrJsValue value) {
    jsWriteBarrier(helper);
    helper->elements.data[slot] = value;
}

JsIteratorRecord recordAt(const JsInternalObject* helper, uint32_t slot) {
    return {.iterator = helper->elements.data[slot], .next = helper->elements.data[slot + 1]};
}

double counterOf(const JsInternalObject* helper) {
    return jsNumberOf(helper->primitive);
}

void countUp(JsInternalObject* helper) {
    helper->primitive = jsNumber(counterOf(helper) + 1);
}

// A new array of the buffer of a chunk or a window.
PrJsValue bufferArray(JsRealm* realm, const JsInternalObject* helper) {
    JsArrayObject* array = jsArrayCreate(realm->heap, realm, 0);
    for (uint32_t i = HelperSlot_Buffer; i < helper->elements.count; ++i)
        jsArrayPush(array, helper->elements.data[i]);
    return jsCellValue(array);
}

// ---------------------------------------------------------------------------------------------------------------------
// zip's records

uint32_t zipCount(const JsInternalObject* helper) {
    return helper->elements.count / ZipRecord_Count;
}

PrJsValue zipValue(const JsInternalObject* helper, uint32_t index, uint32_t field) {
    return helper->elements.data[HelperSlot_ZipFirst + index * ZipRecord_Count + field];
}

void setZipValue(JsInternalObject* helper, uint32_t index, uint32_t field, PrJsValue value) {
    setSlot(helper, HelperSlot_ZipFirst + index * ZipRecord_Count + field, value);
}

uint32_t zipModeOf(const JsInternalObject* helper) {
    return helper->magic >> kZipModeShift;
}

// IteratorCloseAll (ecma262/#sec-iteratorcloseall) of zip's open iterators, in reverse order, with a throw completion
// that is pending: the errors of their returns are lost.
bool zipCloseAbruptly(JsRealm* realm, JsInternalObject* helper) {
    for (uint32_t i = zipCount(helper); i-- != 0;) {
        if (jsToBoolean(zipValue(helper, i, ZipRecord_Open))) {
            setZipValue(helper, i, ZipRecord_Open, jsBool(false));
            jsIteratorCloseQuietly(realm, zipValue(helper, i, ZipRecord_Iterator));
        }
    }
    return false;
}

// IteratorCloseAll of zip's open iterators with a normal or return completion: the first error of a return throws, and
// the iterators after it close quietly.
bool zipClose(JsRealm* realm, JsInternalObject* helper) {
    for (uint32_t i = zipCount(helper); i-- != 0;) {
        if (!jsToBoolean(zipValue(helper, i, ZipRecord_Open)))
            continue;
        setZipValue(helper, i, ZipRecord_Open, jsBool(false));
        if (!jsIteratorClose(realm, zipValue(helper, i, ZipRecord_Iterator)))
            return zipCloseAbruptly(realm, helper);
    }
    return true;
}

// IteratorZip's closure (tc39/proposal-joint-iteration/#sec-IteratorZip), up to its next yield: writes the results, or
// done.
bool zipStep(JsRealm* realm, JsInternalObject* helper, PrJsValue* out, bool* done) {
    JsHeap* heap = realm->heap;
    uint32_t count = zipCount(helper);
    *done = true;
    if (count == 0)
        return true;
    uint32_t mode = zipModeOf(helper);
    JsArrayObject* results = jsArrayCreate(heap, realm, 0);
    for (uint32_t i = 0; i < count; ++i) {
        PrJsValue value = zipValue(helper, i, ZipRecord_Padding);
        if (!jsIsUndefined(zipValue(helper, i, ZipRecord_Iterator))) {
            JsIteratorRecord record = {
                .iterator = zipValue(helper, i, ZipRecord_Iterator),
                .next = zipValue(helper, i, ZipRecord_Next),
            };
            bool finished = false;
            if (!jsIteratorStep(realm, record, &value, &finished)) {
                setZipValue(helper, i, ZipRecord_Open, jsBool(false));
                return zipCloseAbruptly(realm, helper);
            }
            if (finished) {
                setZipValue(helper, i, ZipRecord_Open, jsBool(false));
                if (mode == JsZipMode_Shortest)
                    return zipClose(realm, helper);
                if (mode == JsZipMode_Strict) {
                    if (i != 0) {
                        typeError(realm, "zip's iterators have different lengths");
                        return zipCloseAbruptly(realm, helper);
                    }
                    for (uint32_t k = 1; k < count; ++k) {
                        JsIteratorRecord other = {
                            .iterator = zipValue(helper, k, ZipRecord_Iterator),
                            .next = zipValue(helper, k, ZipRecord_Next),
                        };
                        PrJsValue ignored = kJsUndefined;
                        bool otherDone = false;
                        if (!jsIteratorStep(realm, other, &ignored, &otherDone)) {
                            setZipValue(helper, k, ZipRecord_Open, jsBool(false));
                            return zipCloseAbruptly(realm, helper);
                        }
                        if (!otherDone) {
                            typeError(realm, "zip's iterators have different lengths");
                            return zipCloseAbruptly(realm, helper);
                        }
                        setZipValue(helper, k, ZipRecord_Open, jsBool(false));
                    }
                    return true;
                }
                // Longest pads for an iterator that is done, until every iterator is.
                bool open = false;
                for (uint32_t k = 0; k < count && !open; ++k)
                    open = jsToBoolean(zipValue(helper, k, ZipRecord_Open));
                if (!open)
                    return true;
                setZipValue(helper, i, ZipRecord_Iterator, kJsUndefined);
                value = zipValue(helper, i, ZipRecord_Padding);
            }
        }
        jsArrayPush(results, value);
    }
    *done = false;
    if (!has(helper, JsHelperFlag_Keyed)) {
        *out = jsCellValue(results);
        return true;
    }
    JsObject* object = jsObjectCreate(heap, nullptr, JsObjectClass_Plain);
    for (uint32_t i = 0; i < count; ++i) {
        JsKey key = {};
        if (!jsToPropertyKey(realm, zipValue(helper, i, ZipRecord_Key), &key) ||
                !jsCreateDataProperty(realm, object, key, results->elements.data[i]))
            return zipCloseAbruptly(realm, helper);
    }
    *out = jsCellValue(object);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// The closures

// Runs a helper's closure up to its next yield: writes the value that it yields, or done.
bool helperStep(JsRealm* realm, JsInternalObject* helper, PrJsValue* out, bool* done) {
    *out = kJsUndefined;
    *done = true;
    JsHelperKind kind = kindOf(helper);
    if (kind == JsHelperKind_Zip)
        return zipStep(realm, helper, out, done);
    JsIteratorRecord iterated = recordAt(helper, HelperSlot_Iterator);
    PrJsValue argument = helper->elements.data[HelperSlot_Argument];
    PrJsValue value = kJsUndefined;
    bool finished = false;
    switch (kind) {
        case JsHelperKind_Map: {
            if (!jsIteratorStep(realm, iterated, &value, &finished))
                return false;
            if (finished)
                return true;
            PrJsValue args[2] = {value, helper->primitive};
            if (!jsCall(realm, argument, kJsUndefined, args, 2, out))
                return closeAbruptly(realm, iterated.iterator);
            countUp(helper);
            *done = false;
            return true;
        }
        case JsHelperKind_Filter:
            for (;;) {
                if (!jsIteratorStep(realm, iterated, &value, &finished))
                    return false;
                if (finished)
                    return true;
                PrJsValue args[2] = {value, helper->primitive};
                PrJsValue selected = kJsUndefined;
                if (!jsCall(realm, argument, kJsUndefined, args, 2, &selected))
                    return closeAbruptly(realm, iterated.iterator);
                countUp(helper);
                if (jsToBoolean(selected)) {
                    *out = value;
                    *done = false;
                    return true;
                }
            }
        case JsHelperKind_Take: {
            double remaining = jsNumberOf(argument);
            if (remaining == 0)
                return jsIteratorClose(realm, iterated.iterator);
            if (remaining != kPrF64Infinity)
                setSlot(helper, HelperSlot_Argument, jsNumber(remaining - 1));
            if (!jsIteratorStep(realm, iterated, out, &finished))
                return false;
            *done = finished;
            return true;
        }
        case JsHelperKind_Drop: {
            if (!has(helper, JsHelperFlag_Dropped)) {
                for (double remaining = jsNumberOf(argument); remaining > 0; --remaining) {
                    if (remaining != kPrF64Infinity)
                        setSlot(helper, HelperSlot_Argument, jsNumber(remaining - 1));
                    if (!jsIteratorStep(realm, iterated, &value, &finished))
                        return false;
                    if (finished)
                        return true;
                }
                setFlag(helper, JsHelperFlag_Dropped, true);
            }
            if (!jsIteratorStep(realm, iterated, out, &finished))
                return false;
            *done = finished;
            return true;
        }
        case JsHelperKind_FlatMap:
            for (;;) {
                if (has(helper, JsHelperFlag_Inner)) {
                    JsIteratorRecord inner = recordAt(helper, HelperSlot_InnerIterator);
                    if (!jsIteratorStep(realm, inner, &value, &finished))
                        return closeAbruptly(realm, iterated.iterator);
                    if (!finished) {
                        *out = value;
                        *done = false;
                        return true;
                    }
                    setFlag(helper, JsHelperFlag_Inner, false);
                    continue;
                }
                if (!jsIteratorStep(realm, iterated, &value, &finished))
                    return false;
                if (finished)
                    return true;
                PrJsValue args[2] = {value, helper->primitive};
                PrJsValue mapped = kJsUndefined;
                JsIteratorRecord inner = {};
                if (!jsCall(realm, argument, kJsUndefined, args, 2, &mapped) ||
                        !iteratorFlattenable(realm, mapped, false, &inner))
                    return closeAbruptly(realm, iterated.iterator);
                setSlot(helper, HelperSlot_InnerIterator, inner.iterator);
                setSlot(helper, HelperSlot_InnerNext, inner.next);
                setFlag(helper, JsHelperFlag_Inner, true);
                countUp(helper);
            }
        case JsHelperKind_Chunks:
        case JsHelperKind_Windows: {
            if (has(helper, JsHelperFlag_Exhausted))
                return true;
            double size = jsNumberOf(argument);
            for (;;) {
                if (!jsIteratorStep(realm, iterated, &value, &finished))
                    return false;
                uint32_t buffered = helper->elements.count - HelperSlot_Buffer;
                if (finished) {
                    setFlag(helper, JsHelperFlag_Exhausted, true);
                    // A last chunk holds what remains, and a last window is an undersized one that allows it.
                    bool last = buffered != 0;
                    if (kind == JsHelperKind_Windows)
                        last = last && has(helper, JsHelperFlag_Partial) && double(buffered) < size;
                    if (last) {
                        *out = bufferArray(realm, helper);
                        *done = false;
                    }
                    return true;
                }
                jsWriteBarrier(helper);
                if (kind == JsHelperKind_Windows && double(buffered) == size)
                    helper->elements.erase(HelperSlot_Buffer);
                helper->elements.push(value);
                if (double(helper->elements.count - HelperSlot_Buffer) == size) {
                    *out = bufferArray(realm, helper);
                    if (kind == JsHelperKind_Chunks)
                        helper->elements.resize(HelperSlot_Buffer);
                    *done = false;
                    return true;
                }
            }
        }
        case JsHelperKind_Concat:
            for (;;) {
                if (has(helper, JsHelperFlag_Inner)) {
                    JsIteratorRecord inner = recordAt(helper, HelperSlot_InnerIterator);
                    if (!jsIteratorStep(realm, inner, &value, &finished))
                        return false;
                    if (!finished) {
                        *out = value;
                        *done = false;
                        return true;
                    }
                    setFlag(helper, JsHelperFlag_Inner, false);
                    continue;
                }
                uint32_t item = HelperSlot_ConcatItems + uint32_t(counterOf(helper)) * 2;
                if (item >= helper->elements.count)
                    return true;
                countUp(helper);
                PrJsValue iterable = helper->elements.data[item];
                PrJsValue opener = helper->elements.data[item + 1];
                PrJsValue iterator = kJsUndefined;
                if (!jsCall(realm, opener, iterable, nullptr, 0, &iterator))
                    return false;
                if (jsObjectOf(iterator) == nullptr)
                    return typeError(realm, "Symbol.iterator returned what is not an object");
                JsIteratorRecord inner = {};
                if (!iteratorDirect(realm, iterator, &inner))
                    return false;
                setSlot(helper, HelperSlot_InnerIterator, inner.iterator);
                setSlot(helper, HelperSlot_InnerNext, inner.next);
                setFlag(helper, JsHelperFlag_Inner, true);
            }
        default:
            PR_ASSERT(false);
            return true;
    }
}

// The return of a helper that is suspended at a yield: closes what its closure iterates, as a return completion of the
// yield does.
bool helperReturn(JsRealm* realm, JsInternalObject* helper) {
    JsHelperKind kind = kindOf(helper);
    if (kind == JsHelperKind_Zip)
        return zipClose(realm, helper);
    if (kind == JsHelperKind_Concat)
        return jsIteratorClose(realm, helper->elements.data[HelperSlot_InnerIterator]);
    PrJsValue iterator = helper->elements.data[HelperSlot_Iterator];
    // A last chunk or window yields after the underlying iterator is done, which has nothing to close.
    if (has(helper, JsHelperFlag_Exhausted))
        return true;
    if (kind == JsHelperKind_FlatMap && !jsIteratorClose(realm, helper->elements.data[HelperSlot_InnerIterator]))
        return closeAbruptly(realm, iterator);
    return jsIteratorClose(realm, iterator);
}

// The return of a helper that has not started: closes its underlying iterators.
bool helperReturnAtStart(JsRealm* realm, JsInternalObject* helper) {
    JsHelperKind kind = kindOf(helper);
    if (kind == JsHelperKind_Zip)
        return zipClose(realm, helper);
    if (kind == JsHelperKind_Concat)
        return true;
    return jsIteratorClose(realm, helper->elements.data[HelperSlot_Iterator]);
}

JsInternalObject* PR_NULLABLE thisHelper(JsCallInfo* call) {
    JsObject* object = jsObjectOf(call->receiver);
    if (object == nullptr || object->objectClass != JsObjectClass_IteratorHelper) {
        typeError(call->realm, "the receiver is not an iterator helper");
        return nullptr;
    }
    return jsAs<JsInternalObject>(object);
}

// %IteratorHelperPrototype%.next (ecma262/#sec-%iteratorhelperprototype%.next): GeneratorResume of the helper.
bool helperNext(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* helper = thisHelper(call);
    if (helper == nullptr)
        return false;
    if (helper->length == JsHelperState_Executing)
        return typeError(realm, "the iterator helper is already running");
    if (helper->length == JsHelperState_Completed)
        return result(call, jsCellValue(jsIterResult(realm, kJsUndefined, true)));
    helper->length = JsHelperState_Executing;
    PrJsValue value = kJsUndefined;
    bool done = true;
    bool ok = helperStep(realm, helper, &value, &done);
    helper->length = ok && !done ? JsHelperState_SuspendedYield : JsHelperState_Completed;
    return ok && result(call, jsCellValue(jsIterResult(realm, value, done)));
}

// %IteratorHelperPrototype%.return (ecma262/#sec-%iteratorhelperprototype%.return): closes the underlying iterators of
// a helper that has not started, and otherwise GeneratorResumeAbrupt with a return completion.
bool helperReturnMethod(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* helper = thisHelper(call);
    if (helper == nullptr)
        return false;
    if (helper->length == JsHelperState_Executing)
        return typeError(realm, "the iterator helper is already running");
    uint32_t state = helper->length;
    bool ok = true;
    if (state == JsHelperState_SuspendedStart) {
        helper->length = JsHelperState_Completed;
        ok = helperReturnAtStart(realm, helper);
    } else if (state == JsHelperState_SuspendedYield) {
        helper->length = JsHelperState_Executing;
        ok = helperReturn(realm, helper);
        helper->length = JsHelperState_Completed;
    }
    return ok && result(call, jsCellValue(jsIterResult(realm, kJsUndefined, true)));
}

// ---------------------------------------------------------------------------------------------------------------------
// Iterator.prototype's methods

// map (ecma262/#sec-iterator.prototype.map), filter (ecma262/#sec-iterator.prototype.filter) and flatMap
// (ecma262/#sec-iterator.prototype.flatmap), by the magic: the JsHelperKind.
bool callbackHelper(JsCallInfo* call) {
    JsIteratorRecord iterated = {};
    if (!thisObject(call) || !callableArgument(call, 0) || !iteratorDirect(call->realm, call->receiver, &iterated))
        return false;
    return result(call, jsCellValue(helperOf(call->realm, call->callee->magic, iterated, jsArg(call, 0))));
}

// take (ecma262/#sec-iterator.prototype.take) and drop (ecma262/#sec-iterator.prototype.drop), by the magic: the
// JsHelperKind.
bool limitHelper(JsCallInfo* call) {
    double limit = 0;
    JsIteratorRecord iterated = {};
    if (!thisObject(call) || !limitArgument(call, &limit) || !iteratorDirect(call->realm, call->receiver, &iterated))
        return false;
    return result(call, jsCellValue(helperOf(call->realm, call->callee->magic, iterated, jsNumber(limit))));
}

// chunks (tc39/proposal-iterator-chunking/#sec-iterator.prototype.chunks).
bool iteratorChunks(JsCallInfo* call) {
    double size = 0;
    JsIteratorRecord iterated = {};
    if (!thisObject(call) || !sizeArgument(call, &size) || !iteratorDirect(call->realm, call->receiver, &iterated))
        return false;
    return result(call, jsCellValue(helperOf(call->realm, JsHelperKind_Chunks, iterated, jsNumber(size))));
}

// windows (tc39/proposal-iterator-chunking/#sec-iterator.prototype.windows), whose undersized is "only-full" or
// "allow-partial".
bool iteratorWindows(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    double size = 0;
    if (!thisObject(call) || !sizeArgument(call, &size))
        return false;
    PrJsValue undersized = jsArg(call, 1);
    const JsString* text = jsStringOf(undersized);
    bool partial = text != nullptr && jsStringView(text) == "allow-partial";
    if (!jsIsUndefined(undersized) && !partial && !(text != nullptr && jsStringView(text) == "only-full"))
        return refuseArgument(realm, call->receiver, PrJsErrorKind_TypeError,
            "undersized is neither \"only-full\" nor \"allow-partial\"");
    JsIteratorRecord iterated = {};
    if (!iteratorDirect(realm, call->receiver, &iterated))
        return false;
    JsInternalObject* helper = helperOf(realm, JsHelperKind_Windows, iterated, jsNumber(size));
    setFlag(helper, JsHelperFlag_Partial, partial);
    return result(call, jsCellValue(helper));
}

// reduce (ecma262/#sec-iterator.prototype.reduce).
bool iteratorReduce(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsIteratorRecord iterated = {};
    if (!thisObject(call) || !callableArgument(call, 0) || !iteratorDirect(realm, call->receiver, &iterated))
        return false;
    PrJsValue accumulator = jsArg(call, 1);
    double counter = 0;
    bool done = false;
    if (call->argc < 2) {
        if (!jsIteratorStep(realm, iterated, &accumulator, &done))
            return false;
        if (done)
            return typeError(realm, "reduce of an empty iterator with no initial value");
        counter = 1;
    }
    for (;; ++counter) {
        PrJsValue value = kJsUndefined;
        if (!jsIteratorStep(realm, iterated, &value, &done))
            return false;
        if (done)
            return result(call, accumulator);
        PrJsValue args[3] = {accumulator, value, jsNumber(counter)};
        if (!jsCall(realm, jsArg(call, 0), kJsUndefined, args, 3, &accumulator))
            return closeAbruptly(realm, iterated.iterator);
    }
}

// toArray (ecma262/#sec-iterator.prototype.toarray).
bool iteratorToArray(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsIteratorRecord iterated = {};
    if (!thisObject(call) || !iteratorDirect(realm, call->receiver, &iterated))
        return false;
    JsArrayObject* items = jsArrayCreate(call->heap, realm, 0);
    for (;;) {
        PrJsValue value = kJsUndefined;
        bool done = false;
        if (!jsIteratorStep(realm, iterated, &value, &done))
            return false;
        if (done)
            return result(call, jsCellValue(items));
        jsArrayPush(items, value);
    }
}

// What forEach, some, every and find do with each value's answer.
enum {
    JsVisit_ForEach,
    JsVisit_Some,
    JsVisit_Every,
    JsVisit_Find,
};
typedef uint32_t JsVisit;

// forEach (ecma262/#sec-iterator.prototype.foreach), some (ecma262/#sec-iterator.prototype.some), every
// (ecma262/#sec-iterator.prototype.every) and find (ecma262/#sec-iterator.prototype.find), by the magic: the JsVisit.
bool iteratorVisit(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsIteratorRecord iterated = {};
    if (!thisObject(call) || !callableArgument(call, 0) || !iteratorDirect(realm, call->receiver, &iterated))
        return false;
    uint32_t visit = call->callee->magic;
    for (double counter = 0;; ++counter) {
        PrJsValue value = kJsUndefined;
        bool done = false;
        if (!jsIteratorStep(realm, iterated, &value, &done))
            return false;
        if (done) {
            if (visit == JsVisit_Some)
                return result(call, jsBool(false));
            if (visit == JsVisit_Every)
                return result(call, jsBool(true));
            return result(call, kJsUndefined);
        }
        PrJsValue args[2] = {value, jsNumber(counter)};
        PrJsValue answer = kJsUndefined;
        if (!jsCall(realm, jsArg(call, 0), kJsUndefined, args, 2, &answer))
            return closeAbruptly(realm, iterated.iterator);
        if (visit == JsVisit_ForEach || jsToBoolean(answer) == (visit == JsVisit_Every))
            continue;
        if (!jsIteratorClose(realm, iterated.iterator))
            return false;
        if (visit == JsVisit_Some)
            return result(call, jsBool(true));
        if (visit == JsVisit_Every)
            return result(call, jsBool(false));
        return result(call, value);
    }
}

// includes (tc39/proposal-iterator-includes/#sec-iterator.prototype.includes): whether a value after the skipped ones
// is the search element, as SameValueZero (ecma262/#sec-samevaluezero) compares.
bool iteratorIncludes(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    if (!thisObject(call))
        return false;
    PrJsValue skipped = jsArg(call, 1);
    double toSkip = 0;
    if (!jsIsUndefined(skipped)) {
        if (!jsIsNumber(skipped))
            return refuseArgument(realm, call->receiver, PrJsErrorKind_TypeError, "skippedElements is not a number");
        toSkip = jsNumberOf(skipped);
        bool infinite = toSkip == kPrF64Infinity || toSkip == -kPrF64Infinity;
        if (!infinite && !isIntegralNumber(skipped))
            return refuseArgument(realm, call->receiver, PrJsErrorKind_TypeError, "skippedElements is not an integer");
        if (toSkip < 0 || (toSkip > 9007199254740991.0 && toSkip != kPrF64Infinity))
            return refuseArgument(realm, call->receiver, PrJsErrorKind_RangeError, "skippedElements is out of range");
    }
    JsIteratorRecord iterated = {};
    if (!iteratorDirect(realm, call->receiver, &iterated))
        return false;
    for (double skippedCount = 0;; ++skippedCount) {
        PrJsValue value = kJsUndefined;
        bool done = false;
        if (!jsIteratorStep(realm, iterated, &value, &done))
            return false;
        if (done)
            return result(call, jsBool(false));
        if (skippedCount >= toSkip && jsSameValueZero(value, jsArg(call, 0)))
            return jsIteratorClose(realm, iterated.iterator) && result(call, jsBool(true));
    }
}

// join (tc39/proposal-iterator-join/#sec-iterator.prototype.join): the values' strings between separators, the empty
// string for undefined and null.
bool iteratorJoin(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    if (!thisObject(call))
        return false;
    JsString* separator = nullptr;
    if (jsIsUndefined(jsArg(call, 0)))
        separator = jsStringFromText(heap, ",");
    else if (!jsToString(realm, jsArg(call, 0), &separator))
        return closeAbruptly(realm, call->receiver);
    JsIteratorRecord iterated = {};
    if (!iteratorDirect(realm, call->receiver, &iterated))
        return false;
    JsStringBuilder builder = {};
    for (bool first = true;; first = false) {
        PrJsValue value = kJsUndefined;
        bool done = false;
        if (!jsIteratorStep(realm, iterated, &value, &done)) {
            builder.reset();
            return false;
        }
        if (done)
            return builder.finish(call->realm, &call->result);
        if (!first)
            builder.append(separator);
        if (jsIsNullish(value))
            continue;
        JsString* text = nullptr;
        if (!jsToString(realm, value, &text)) {
            builder.reset();
            return closeAbruptly(realm, iterated.iterator);
        }
        builder.append(text);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// The Iterator constructor and its functions

// Iterator (ecma262/#sec-iterator-constructor), an abstract class that only a subclass constructs.
bool iteratorConstruct(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    if (!call->construct || jsObjectOf(call->newTarget) == call->callee)
        return typeError(realm, "Iterator is an abstract class");
    JsObject* prototype = nullptr;
    if (!jsPrototypeFromConstructor(realm, call->newTarget, [](const JsRealm* r) { return r->iteratorPrototype; },
            &prototype))
        return false;
    return result(call, jsCellValue(jsObjectCreate(call->heap, prototype, JsObjectClass_Plain)));
}

// Iterator.from (ecma262/#sec-iterator.from): an iterator that inherits Iterator.prototype as it is, and any other in a
// wrapper of %WrapForValidIteratorPrototype%.
bool iteratorFrom(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsIteratorRecord record = {};
    if (!iteratorFlattenable(realm, jsArg(call, 0), true, &record))
        return false;
    bool instance = false;
    if (!jsOrdinaryHasInstance(realm, jsCellValue(realm->iteratorConstructor), record.iterator, &instance))
        return false;
    if (instance)
        return result(call, record.iterator);
    JsInternalObject* wrapper = jsObjectCreateAs<JsInternalObject>(call->heap, realm->wrapForValidIteratorPrototype,
        JsObjectClass_WrapForValidIterator);
    wrapper->elements.push(record.iterator);
    wrapper->elements.push(record.next);
    return result(call, jsCellValue(wrapper));
}

JsInternalObject* PR_NULLABLE thisWrapper(JsCallInfo* call) {
    JsObject* object = jsObjectOf(call->receiver);
    if (object == nullptr || object->objectClass != JsObjectClass_WrapForValidIterator) {
        typeError(call->realm, "the receiver is not a wrapper of Iterator.from");
        return nullptr;
    }
    return jsAs<JsInternalObject>(object);
}

// %WrapForValidIteratorPrototype%.next (ecma262/#sec-%wrapforvaliditeratorprototype%.next).
bool wrapperNext(JsCallInfo* call) {
    JsInternalObject* wrapper = thisWrapper(call);
    return wrapper != nullptr &&
        jsCall(call->realm, wrapper->elements.data[1], wrapper->elements.data[0], nullptr, 0, &call->result);
}

// %WrapForValidIteratorPrototype%.return (ecma262/#sec-%wrapforvaliditeratorprototype%.return).
bool wrapperReturn(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* wrapper = thisWrapper(call);
    if (wrapper == nullptr)
        return false;
    PrJsValue iterator = wrapper->elements.data[0];
    PrJsValue returnMethod = kJsUndefined;
    if (!jsGetMethod(realm, iterator, nameKey(call->heap, "return"), &returnMethod))
        return false;
    if (jsIsUndefined(returnMethod))
        return result(call, jsCellValue(jsIterResult(realm, kJsUndefined, true)));
    return jsCall(realm, returnMethod, iterator, nullptr, 0, &call->result);
}

// Iterator.concat (tc39/proposal-iterator-sequencing/#sec-iterator.concat): a helper that iterates each item in turn.
bool iteratorConcat(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* helper = helperCreate(realm, JsHelperKind_Concat);
    helper->elements.resize(HelperSlot_ConcatItems);
    for (uint32_t i = 0; i < HelperSlot_ConcatItems; ++i)
        helper->elements.data[i] = kJsUndefined;
    call->result = jsCellValue(helper);
    for (uint32_t i = 0; i < call->argc; ++i) {
        PrJsValue item = call->args[i];
        if (jsObjectOf(item) == nullptr)
            return typeError(realm, "concat takes iterable objects");
        PrJsValue opener = kJsUndefined;
        if (!jsGetMethod(realm, item, jsWellKnownKey(call->heap, JsWellKnown_Iterator), &opener))
            return false;
        if (jsIsUndefined(opener))
            return typeError(realm, "concat takes iterable objects");
        jsWriteBarrier(helper);
        helper->elements.push(item);
        helper->elements.push(opener);
    }
    return true;
}

// GetOptionsObject (ecma262/#sec-getoptionsobject) and zip's mode and padding option: writes the mode, and the padding
// option of longest mode, or undefined.
bool zipOptions(JsCallInfo* call, uint32_t* mode, PrJsValue* padding) {
    JsRealm* realm = call->realm;
    PrJsValue options = jsArg(call, 1);
    *mode = JsZipMode_Shortest;
    *padding = kJsUndefined;
    if (jsIsUndefined(options))
        return true;
    if (jsObjectOf(options) == nullptr)
        return typeError(realm, "zip's options are not an object");
    PrJsValue modeValue = kJsUndefined;
    if (!jsGet(realm, options, nameKey(call->heap, "mode"), &modeValue))
        return false;
    if (!jsIsUndefined(modeValue)) {
        const JsString* text = jsStringOf(modeValue);
        PrStringView view = text != nullptr ? jsStringView(text) : PrStringView{};
        if (text != nullptr && view == "longest")
            *mode = JsZipMode_Longest;
        else if (text != nullptr && view == "strict")
            *mode = JsZipMode_Strict;
        else if (text == nullptr || view != "shortest")
            return typeError(realm, "zip's mode is not \"shortest\", \"longest\" or \"strict\"");
    }
    if (*mode != JsZipMode_Longest)
        return true;
    if (!jsGet(realm, options, nameKey(call->heap, "padding"), padding))
        return false;
    if (!jsIsUndefined(*padding) && jsObjectOf(*padding) == nullptr)
        return typeError(realm, "zip's padding is not an object");
    return true;
}

// Adds an iterator to a zip helper's records, open.
void zipAdd(JsInternalObject* helper, const JsIteratorRecord& record, PrJsValue key) {
    jsWriteBarrier(helper);
    helper->elements.push(record.iterator);
    helper->elements.push(record.next);
    helper->elements.push(kJsUndefined);
    helper->elements.push(jsBool(true));
    helper->elements.push(key);
}

// Iterator.zip (tc39/proposal-joint-iteration/#sec-iterator.zip).
bool iteratorZip(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    PrJsValue iterables = jsArg(call, 0);
    if (jsObjectOf(iterables) == nullptr)
        return typeError(realm, "zip takes an iterable object");
    uint32_t mode = JsZipMode_Shortest;
    PrJsValue paddingOption = kJsUndefined;
    if (!zipOptions(call, &mode, &paddingOption))
        return false;
    JsInternalObject* helper = helperCreate(realm, JsHelperKind_Zip);
    helper->magic |= mode << kZipModeShift;
    call->result = jsCellValue(helper);
    JsIteratorRecord input = {};
    if (!jsGetIterator(realm, iterables, &input))
        return false;
    for (;;) {
        PrJsValue next = kJsUndefined;
        bool done = false;
        if (!jsIteratorStep(realm, input, &next, &done))
            return zipCloseAbruptly(realm, helper);
        if (done)
            break;
        JsIteratorRecord record = {};
        // The iterators close in reverse order of the input's and then theirs.
        if (!iteratorFlattenable(realm, next, false, &record)) {
            zipCloseAbruptly(realm, helper);
            return closeAbruptly(realm, input.iterator);
        }
        zipAdd(helper, record, kJsUndefined);
    }
    if (mode != JsZipMode_Longest || jsIsUndefined(paddingOption))
        return true;
    JsIteratorRecord paddings = {};
    if (!jsGetIterator(realm, paddingOption, &paddings))
        return zipCloseAbruptly(realm, helper);
    bool usingIterator = true;
    for (uint32_t i = 0; i < zipCount(helper) && usingIterator; ++i) {
        PrJsValue value = kJsUndefined;
        bool done = false;
        if (!jsIteratorStep(realm, paddings, &value, &done))
            return zipCloseAbruptly(realm, helper);
        usingIterator = !done;
        setZipValue(helper, i, ZipRecord_Padding, value);
    }
    if (usingIterator && !jsIteratorClose(realm, paddings.iterator))
        return zipCloseAbruptly(realm, helper);
    return true;
}

// Iterator.zipKeyed (tc39/proposal-joint-iteration/#sec-iterator.zipkeyed): the iterators of an object's own enumerable
// properties that are not undefined, whose results are objects of the properties' keys.
bool iteratorZipKeyed(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsObject* iterables = jsObjectOf(jsArg(call, 0));
    if (iterables == nullptr)
        return typeError(realm, "zipKeyed takes an object");
    uint32_t mode = JsZipMode_Shortest;
    PrJsValue paddingOption = kJsUndefined;
    if (!zipOptions(call, &mode, &paddingOption))
        return false;
    JsInternalObject* helper = helperCreate(realm, JsHelperKind_Zip);
    helper->magic |= (mode << kZipModeShift) | JsHelperFlag_Keyed;
    call->result = jsCellValue(helper);
    RawArray<JsKey> keys{};
    if (!jsOwnPropertyKeys(realm, iterables, &keys))
        return false;
    bool ok = true;
    for (uint32_t i = 0; i < keys.count && ok; ++i) {
        JsDescriptor descriptor = {};
        ok = jsGetOwnProperty(realm, iterables, keys.data[i], &descriptor);
        if (!ok || descriptor.fields == 0 || !descriptor.enumerable)
            continue;
        PrJsValue value = kJsUndefined;
        ok = jsGet(realm, jsCellValue(iterables), keys.data[i], &value);
        if (!ok || jsIsUndefined(value))
            continue;
        JsIteratorRecord record = {};
        ok = iteratorFlattenable(realm, value, false, &record);
        if (ok)
            zipAdd(helper, record, jsKeyValue(call->heap, keys.data[i]));
    }
    keys.reset();
    if (!ok)
        return zipCloseAbruptly(realm, helper);
    if (mode != JsZipMode_Longest || jsIsUndefined(paddingOption))
        return true;
    for (uint32_t i = 0; i < zipCount(helper); ++i) {
        JsKey key = {};
        PrJsValue value = kJsUndefined;
        if (!jsToPropertyKey(realm, zipValue(helper, i, ZipRecord_Key), &key) || !jsGet(realm, paddingOption, key, &value))
            return zipCloseAbruptly(realm, helper);
        setZipValue(helper, i, ZipRecord_Padding, value);
    }
    return true;
}

// SetterThatIgnoresPrototypeProperties (ecma262/#sec-SetterThatIgnoresPrototypeProperties) of Iterator.prototype's
// property `key`: an object other than Iterator.prototype takes the value as its own property.
bool setIgnoringPrototype(JsCallInfo* call, JsKey key) {
    JsRealm* realm = call->realm;
    JsObject* object = jsObjectOf(call->receiver);
    if (object == nullptr)
        return typeError(realm, "the receiver is not an object");
    if (object == realm->iteratorPrototype)
        return typeError(realm, "Iterator.prototype's property cannot be set on itself");
    JsDescriptor descriptor = {};
    if (!jsGetOwnProperty(realm, object, key, &descriptor))
        return false;
    bool ok = false;
    if (descriptor.fields == 0)
        ok = jsCreateDataProperty(realm, object, key, jsArg(call, 0));
    else
        ok = jsSetOn(realm, object, key, jsArg(call, 0), call->receiver, true);
    return ok && result(call, kJsUndefined);
}

// Iterator.prototype.constructor's getter and setter (ecma262/#sec-iterator.prototype.constructor).
bool constructorGet(JsCallInfo* call) {
    return result(call, jsCellValue(call->realm->iteratorConstructor));
}

bool constructorSet(JsCallInfo* call) {
    return setIgnoringPrototype(call, jsKeyName(call->heap->nameConstructor));
}

// Iterator.prototype[Symbol.toStringTag]'s getter and setter (ecma262/#sec-iterator.prototype-%symbol.tostringtag%).
bool tagGet(JsCallInfo* call) {
    return result(call, jsCellValue(jsStringFromText(call->heap, "Iterator")));
}

bool tagSet(JsCallInfo* call) {
    return setIgnoringPrototype(call, jsWellKnownKey(call->heap, JsWellKnown_ToStringTag));
}

void accessor(JsRealm* realm, JsObject* target, JsKey key, PrStringView getterName, JsNativeFn getter,
        PrStringView setterName, JsNativeFn setter) {
    JsHeap* heap = realm->heap;
    JsAccessor* pair = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
    pair->getter = jsCellValue(jsNativeCreate(realm, getterName, 0, getter));
    pair->setter = jsCellValue(jsNativeCreate(realm, setterName, 1, setter));
    jsDefineOwn(heap, target, key, jsCellValue(pair), JsPropertyFlag_Configurable | JsPropertyFlag_Accessor);
}

} // namespace

void jsIteratorHelpersInit(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    JsObject* prototype = realm->iteratorPrototype;
    JsNativeObject* constructor = jsNativeCreate(realm, "Iterator", 0, iteratorConstruct);
    constructor->isConstructor = true;
    realm->iteratorConstructor = constructor;
    jsDefineOwn(heap, constructor, jsKeyName(heap->namePrototype), jsCellValue(prototype), 0);
    jsDefineNamed(realm, realm->global, "Iterator", jsCellValue(constructor), JsPropertyFlag_Hidden);
    method(realm, constructor, "from", 1, iteratorFrom);
    method(realm, constructor, "concat", 0, iteratorConcat);
    method(realm, constructor, "zip", 1, iteratorZip);
    method(realm, constructor, "zipKeyed", 1, iteratorZipKeyed);
    accessor(realm, prototype, jsKeyName(heap->nameConstructor), "get constructor", constructorGet,
        "set constructor", constructorSet);
    accessor(realm, prototype, jsWellKnownKey(heap, JsWellKnown_ToStringTag), "get [Symbol.toStringTag]", tagGet,
        "set [Symbol.toStringTag]", tagSet);
    method(realm, prototype, "map", 1, callbackHelper, JsHelperKind_Map);
    method(realm, prototype, "filter", 1, callbackHelper, JsHelperKind_Filter);
    method(realm, prototype, "take", 1, limitHelper, JsHelperKind_Take);
    method(realm, prototype, "drop", 1, limitHelper, JsHelperKind_Drop);
    method(realm, prototype, "flatMap", 1, callbackHelper, JsHelperKind_FlatMap);
    method(realm, prototype, "chunks", 1, iteratorChunks);
    method(realm, prototype, "windows", 1, iteratorWindows);
    method(realm, prototype, "reduce", 1, iteratorReduce);
    method(realm, prototype, "toArray", 0, iteratorToArray);
    method(realm, prototype, "forEach", 1, iteratorVisit, JsVisit_ForEach);
    method(realm, prototype, "some", 1, iteratorVisit, JsVisit_Some);
    method(realm, prototype, "every", 1, iteratorVisit, JsVisit_Every);
    method(realm, prototype, "find", 1, iteratorVisit, JsVisit_Find);
    method(realm, prototype, "includes", 1, iteratorIncludes);
    method(realm, prototype, "join", 1, iteratorJoin);

    JsObject* helpers = jsObjectCreate(heap, prototype, JsObjectClass_Plain);
    realm->iteratorHelperPrototype = helpers;
    method(realm, helpers, "next", 0, helperNext);
    method(realm, helpers, "return", 0, helperReturnMethod);
    jsDefineOwn(heap, helpers, jsWellKnownKey(heap, JsWellKnown_ToStringTag),
        jsCellValue(jsStringFromText(heap, "Iterator Helper")), JsPropertyFlag_Configurable);

    JsObject* wrappers = jsObjectCreate(heap, prototype, JsObjectClass_Plain);
    realm->wrapForValidIteratorPrototype = wrappers;
    method(realm, wrappers, "next", 0, wrapperNext);
    method(realm, wrappers, "return", 0, wrapperReturn);
}

} // namespace pr_impl
