// Iteration: GetIterator (ecma262/#sec-getiterator), IteratorStep (ecma262/#sec-iteratorstep) and IteratorClose
// (ecma262/#sec-iteratorclose), %IteratorPrototype%, and the iterators of arrays and strings. An array's iterator holds
// the array in `target` until it is done, its index in `primitive`, and its kind in `magic`. A string's iterator holds
// the string in `primitive` until it is done, and its index in `length`.
//
// ecma262 - https://tc39.es/ecma262/#sec-iteration

#include "js/src/js_iterator.h"

#include "js/src/js_api.h"
#include "js/src/js_interp.h"
#include "js/src/js_object.h"
#include "js/src/js_symbol.h"
#include "js/src/js_typed_array.h"

namespace pr_impl {

namespace {

bool result(JsCallInfo* call, PrJsValue value) {
    call->result = value;
    return true;
}

bool returnThis(JsCallInfo* call) {
    return result(call, call->receiver);
}

JsInternalObject* PR_NULLABLE iteratorOf(JsCallInfo* call, JsObjectClass objectClass) {
    JsObject* object = jsObjectOf(call->receiver);
    return object != nullptr && object->objectClass == objectClass ? jsAs<JsInternalObject>(object) : nullptr;
}

// The step of an array's iterator, as %ArrayIteratorPrototype%.next (ecma262/#sec-%arrayiteratorprototype%.next) takes
// it: its next value, or done.
bool arrayIteratorStep(JsRealm* realm, JsInternalObject* iterator, PrJsValue* value, bool* done) {
    *value = kJsUndefined;
    *done = true;
    JsObject* array = iterator->target;
    if (array == nullptr)
        return true;
    double index = jsNumberOf(iterator->primitive);
    PrJsValue lengthValue = kJsUndefined;
    double length = 0;
    if (array->objectClass == JsObjectClass_Array) {
        length = jsAs<JsArrayObject>(array)->length;
    } else if (array->objectClass == JsObjectClass_TypedArray) {
        const JsInternalObject* typedArray = jsAs<JsInternalObject>(array);
        if (jsViewOutOfBounds(typedArray))
            return jsThrow(realm, PrJsErrorKind_TypeError, "the typed array's buffer is detached or too short for it");
        length = double(jsTypedArrayLength(typedArray));
    } else if (!jsGet(realm, jsCellValue(array), jsKeyName(realm->heap->nameLength), &lengthValue) ||
            !jsToNumber(realm, lengthValue, &length)) {
        return false;
    }
    length = jsToIntegerOrInfinity(length);
    if (index >= length) {
        iterator->target = nullptr;
        return true;
    }
    iterator->primitive = jsNumber(index + 1);
    *done = false;
    if (iterator->magic == PrJsIterationKind_Keys) {
        *value = jsNumber(index);
        return true;
    }
    JsKey key = {};
    PrJsValue element = kJsUndefined;
    if (!jsToPropertyKey(realm, jsNumber(index), &key) || !jsGet(realm, jsCellValue(array), key, &element))
        return false;
    if (iterator->magic == PrJsIterationKind_Values) {
        *value = element;
        return true;
    }
    JsObject* pair = jsArrayCreate(realm->heap, realm, 0);
    jsArrayPush(pair, jsNumber(index));
    jsArrayPush(pair, element);
    *value = jsCellValue(pair);
    return true;
}

// %ArrayIteratorPrototype%.next (ecma262/#sec-%arrayiteratorprototype%.next).
bool arrayIteratorNext(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* iterator = iteratorOf(call, JsObjectClass_ArrayIterator);
    if (iterator == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the receiver is not an array's iterator");
    PrJsValue value = kJsUndefined;
    bool done = true;
    if (!arrayIteratorStep(realm, iterator, &value, &done))
        return false;
    return result(call, jsCellValue(jsIterResult(realm, value, done)));
}

// Array.prototype's keys (ecma262/#sec-array.prototype.keys), values (ecma262/#sec-array.prototype.values) and entries
// (ecma262/#sec-array.prototype.entries), by the magic: the PrJsIterationKind.
bool arrayIterator(JsCallInfo* call) {
    JsObject* object = nullptr;
    if (!jsToObject(call->realm, call->receiver, &object))
        return false;
    return result(call,
        jsCellValue(jsArrayIteratorCreate(call->realm, object, PrJsIterationKind(call->callee->magic))));
}

// %StringIteratorPrototype%.next (ecma262/#sec-%stringiteratorprototype%.next): the string's code points, a lone
// surrogate as itself.
bool stringIteratorNext(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* iterator = iteratorOf(call, JsObjectClass_StringIterator);
    if (iterator == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the receiver is not a string's iterator");
    const JsString* string = jsStringOf(iterator->primitive);
    if (string == nullptr || iterator->length >= string->length) {
        iterator->primitive = kJsUndefined;
        return result(call, jsCellValue(jsIterResult(realm, kJsUndefined, true)));
    }
    uint32_t at = iterator->length;
    uint32_t size = 1;
    jsStringCodePointAt(string, at, &size);
    iterator->length += size;
    PrJsValue element = jsCellValue(jsStringSlice(call->heap, string, at, at + size));
    return result(call, jsCellValue(jsIterResult(realm, element, false)));
}

bool stringIterator(JsCallInfo* call) {
    if (jsIsNullish(call->receiver))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "a string method's receiver is undefined or null");
    JsString* string = nullptr;
    if (!jsToString(call->realm, call->receiver, &string))
        return false;
    JsInternalObject* iterator = jsObjectCreateAs<JsInternalObject>(call->heap, call->realm->stringIteratorPrototype,
        JsObjectClass_StringIterator);
    iterator->primitive = jsCellValue(string);
    return result(call, jsCellValue(iterator));
}

JsNativeObject* method(JsRealm* realm, JsObject* target, PrStringView name, uint32_t length, JsNativeFn fn,
        uint32_t magic = 0) {
    JsNativeObject* function = jsNativeCreate(realm, name, length, fn, magic);
    jsDefineNamed(realm, target, name, jsCellValue(function), JsPropertyFlag_Hidden);
    return function;
}

// The pairs of a host class's handles (PrJsHostClass::pairFn).
using PairFn = bool (*)(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* key, PrJsValue* value);

// The pairs of a class, which it or a class that it derives from gives.
PairFn pairFnOf(const PrJsHostClass* hostClass) {
    const PrJsHostClass* at = hostClass;
    while (at != nullptr && at->pairFn == nullptr)
        at = at->parent;
    PR_ASSERT(at != nullptr);
    return at->pairFn;
}

// The pair at the iterator's index, which advances it, or done once the wrapper has no pair there.
bool pairIteratorNext(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* iterator = iteratorOf(call, JsObjectClass_PairIterator);
    if (iterator == nullptr || iterator->home != call->callee->home)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the receiver is not the interface's iterator");
    const JsWrapperObject* wrapper = iterator->target != nullptr ? jsAs<JsWrapperObject>(iterator->target) : nullptr;
    PrJsValue key = kJsUndefined;
    PrJsValue value = kJsUndefined;
    if (wrapper == nullptr ||
            !pairFnOf(wrapper->hostClass)(static_cast<PrJsRealm*>(realm), wrapper->handle, iterator->length, &key, &value)) {
        iterator->target = nullptr;
        return result(call, jsCellValue(jsIterResult(realm, kJsUndefined, true)));
    }
    ++iterator->length;
    if (iterator->magic == PrJsIterationKind_Keys)
        return result(call, jsCellValue(jsIterResult(realm, key, false)));
    if (iterator->magic == PrJsIterationKind_Values)
        return result(call, jsCellValue(jsIterResult(realm, value, false)));
    JsObject* pair = jsArrayCreate(call->heap, realm, 0);
    jsArrayPush(pair, key);
    jsArrayPush(pair, value);
    return result(call, jsCellValue(jsIterResult(realm, jsCellValue(pair), false)));
}

// The receiver's wrapper, if it is one of the class that the function's nativeContext names. Throws otherwise.
JsWrapperObject* PR_NULLABLE pairReceiver(JsCallInfo* call) {
    const PrJsHostClass* hostClass = static_cast<const PrJsHostClass*>(call->callee->nativeContext);
    if (prJsValueHandle(call->receiver, hostClass) == nullptr) {
        jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not an object of the interface");
        return nullptr;
    }
    return jsAs<JsWrapperObject>(jsObjectOf(call->receiver));
}

// entries, keys and values, by the magic: an iterator that inherits the function's home, the iterator prototype.
bool pairIterator(JsCallInfo* call) {
    JsWrapperObject* wrapper = pairReceiver(call);
    if (wrapper == nullptr)
        return false;
    JsInternalObject* iterator = jsObjectCreateAs<JsInternalObject>(call->heap, call->callee->home,
        JsObjectClass_PairIterator);
    iterator->target = wrapper;
    iterator->home = call->callee->home;
    iterator->magic = call->callee->magic;
    return result(call, jsCellValue(iterator));
}

// forEach: calls the callback with each pair's value, its key, and the object, reading the pairs as it goes.
bool pairForEach(JsCallInfo* call) {
    JsWrapperObject* wrapper = pairReceiver(call);
    if (wrapper == nullptr)
        return false;
    PrJsValue callback = jsArg(call, 0);
    JsObject* function = jsObjectOf(callback);
    if (function == nullptr || !jsIsCallable(function))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "forEach takes a function");
    PairFn pairs = pairFnOf(wrapper->hostClass);
    PrJsValue key = kJsUndefined;
    PrJsValue value = kJsUndefined;
    for (uint32_t i = 0; pairs(static_cast<PrJsRealm*>(call->realm), wrapper->handle, i, &key, &value); ++i) {
        PrJsValue args[3] = {value, key, call->receiver};
        PrJsValue ignored = kJsUndefined;
        if (!jsCall(call->realm, callback, jsArg(call, 1), args, 3, &ignored))
            return false;
    }
    return result(call, kJsUndefined);
}

} // namespace

bool jsGetIterator(JsRealm* realm, PrJsValue value, JsIteratorRecord* out) {
    PrJsValue method = kJsUndefined;
    if (!jsGetMethod(realm, value, jsWellKnownKey(realm->heap, JsWellKnown_Iterator), &method))
        return false;
    if (jsIsUndefined(method))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the value is not iterable");
    return jsGetIteratorFromMethod(realm, value, method, out);
}

bool jsGetIteratorFromMethod(JsRealm* realm, PrJsValue value, PrJsValue method, JsIteratorRecord* out) {
    PrJsValue iterator = kJsUndefined;
    if (!jsCall(realm, method, value, nullptr, 0, &iterator))
        return false;
    if (jsObjectOf(iterator) == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "Symbol.iterator returned what is not an object");
    out->iterator = iterator;
    return jsGet(realm, iterator, jsKeyName(realm->heap->nameNext), &out->next);
}

bool jsIteratorStep(JsRealm* realm, const JsIteratorRecord& record, PrJsValue* value, bool* done) {
    // An array's iterator whose next is the builtin's steps without a result object, which script cannot see.
    JsObject* iterator = jsObjectOf(record.iterator);
    if (iterator != nullptr && iterator->objectClass == JsObjectClass_ArrayIterator &&
            jsObjectOf(record.next) == realm->arrayIteratorNext)
        return arrayIteratorStep(realm, jsAs<JsInternalObject>(iterator), value, done);
    // The step keeps its value in the current scope, and nothing else that it read.
    JsHeap* heap = realm->heap;
    uint32_t mark = heap->scope.count;
    PrJsValue resultValue = kJsUndefined;
    if (!jsCall(realm, record.next, record.iterator, nullptr, 0, &resultValue))
        return false;
    if (jsObjectOf(resultValue) == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "an iterator's next returned what is not an object");
    PrJsValue doneValue = kJsUndefined;
    if (!jsGet(realm, resultValue, jsKeyName(heap->nameDone), &doneValue))
        return false;
    *done = jsToBoolean(doneValue);
    if (*done) {
        *value = kJsUndefined;
        jsScopeRestore(heap, mark);
        return true;
    }
    if (!jsGet(realm, resultValue, jsKeyName(heap->nameValue), value))
        return false;
    jsScopeRestore(heap, mark);
    jsScopeKeep(heap, *value);
    return true;
}

bool jsIteratorClose(JsRealm* realm, PrJsValue iterator) {
    PrJsValue method = kJsUndefined;
    if (!jsGetMethod(realm, iterator, jsKeyName(jsNameFromText(realm->heap, "return")), &method))
        return false;
    if (jsIsUndefined(method))
        return true;
    PrJsValue resultValue = kJsUndefined;
    if (!jsCall(realm, method, iterator, nullptr, 0, &resultValue))
        return false;
    if (jsObjectOf(resultValue) == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "an iterator's return returned what is not an object");
    return true;
}

void jsIteratorCloseQuietly(JsRealm* realm, PrJsValue iterator) {
    JsHeap* heap = realm->heap;
    // Script that terminates runs nothing more, the iterator's return included, and its termination stays pending.
    if (heap->terminating)
        return;
    // The exception that is pending stays so: what return throws is lost, unless it stops script.
    PrJsValue exception = heap->exception;
    bool hasException = heap->hasException;
    // Nothing else holds the exception while return runs.
    jsScopeKeep(heap, exception);
    heap->exception = kJsUndefined;
    heap->hasException = false;
    PrJsValue method = kJsUndefined;
    if (jsGetMethod(realm, iterator, jsKeyName(jsNameFromText(heap, "return")), &method) && !jsIsUndefined(method)) {
        PrJsValue ignored = kJsUndefined;
        jsCall(realm, method, iterator, nullptr, 0, &ignored);
    }
    if (heap->terminating)
        return;
    heap->exception = exception;
    heap->hasException = hasException;
}

bool jsGroupBy(JsRealm* realm, PrJsValue items, PrJsValue callback,
        bool (*add)(void* PR_NULLABLE context, PrJsValue value, PrJsValue key), void* PR_NULLABLE context) {
    if (jsIsNullish(items))
        return jsThrow(realm, PrJsErrorKind_TypeError, "groupBy takes an iterable");
    JsIteratorRecord record = {};
    if (!jsGetIterator(realm, items, &record))
        return false;
    for (uint64_t index = 0;; ++index) {
        PrJsValue value = kJsUndefined;
        bool done = false;
        if (!jsIteratorStep(realm, record, &value, &done))
            return false;
        if (done)
            return true;
        PrJsValue args[2] = {value, jsNumber(double(index))};
        PrJsValue key = kJsUndefined;
        if (!jsCall(realm, callback, kJsUndefined, args, 2, &key) || !add(context, value, key)) {
            jsIteratorCloseQuietly(realm, record.iterator);
            return false;
        }
    }
}

JsObject* jsIterResult(JsRealm* realm, PrJsValue value, bool done) {
    JsHeap* heap = realm->heap;
    JsObject* object = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    jsDefineOwn(heap, object, jsKeyName(heap->nameValue), value, JsPropertyFlag_Default);
    jsDefineOwn(heap, object, jsKeyName(heap->nameDone), jsBool(done), JsPropertyFlag_Default);
    return object;
}

JsObject* jsArrayIteratorCreate(JsRealm* realm, JsObject* target, PrJsIterationKind kind) {
    JsInternalObject* iterator = jsObjectCreateAs<JsInternalObject>(realm->heap, realm->arrayIteratorPrototype,
        JsObjectClass_ArrayIterator);
    iterator->target = target;
    iterator->primitive = jsNumber(0);
    iterator->magic = kind;
    return iterator;
}

JsObject* jsPairIteratorPrototype(JsRealm* realm, PrStringView name) {
    JsHeap* heap = realm->heap;
    JsObject* prototype = jsObjectCreate(heap, realm->iteratorPrototype, JsObjectClass_Plain);
    // next is enumerable, as an interface's operations are (webidl/#es-iterator-prototype-object).
    JsNativeObject* next = jsNativeCreate(realm, "next", 0, pairIteratorNext);
    jsDefineNamed(realm, prototype, "next", jsCellValue(next), JsPropertyFlag_Default);
    next->home = prototype;
    PrRawString tag = prRawStringCopy(name);
    prRawStringAppend(&tag, " Iterator");
    jsDefineOwn(heap, prototype, jsWellKnownKey(heap, JsWellKnown_ToStringTag),
        jsCellValue(jsStringFromText(heap, prRawStringView(&tag))), JsPropertyFlag_Configurable);
    prRawStringReset(&tag);
    return prototype;
}

JsObject* jsPairIteratorFunction(JsRealm* realm, PrStringView name, PrJsIterationKind kind,
        const PrJsHostClass* hostClass, JsObject* prototype) {
    JsNativeObject* function = jsNativeCreate(realm, name, 0, pairIterator, kind);
    function->home = prototype;
    function->nativeContext = const_cast<PrJsHostClass*>(hostClass);
    return function;
}

JsObject* jsPairForEachFunction(JsRealm* realm, const PrJsHostClass* hostClass) {
    JsNativeObject* function = jsNativeCreate(realm, "forEach", 1, pairForEach);
    function->nativeContext = const_cast<PrJsHostClass*>(hostClass);
    return function;
}

void jsIteratorInit(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    JsObject* iteratorPrototype = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    realm->iteratorPrototype = iteratorPrototype;
    jsDefineOwn(heap, iteratorPrototype, jsWellKnownKey(heap, JsWellKnown_Iterator),
        jsCellValue(jsNativeCreate(realm, "[Symbol.iterator]", 0, returnThis)), JsPropertyFlag_Hidden);

    JsObject* arrayIterators = jsObjectCreate(heap, iteratorPrototype, JsObjectClass_Plain);
    realm->arrayIteratorPrototype = arrayIterators;
    realm->arrayIteratorNext = method(realm, arrayIterators, "next", 0, arrayIteratorNext);
    jsDefineOwn(heap, arrayIterators, jsWellKnownKey(heap, JsWellKnown_ToStringTag),
        jsCellValue(jsStringFromText(heap, "Array Iterator")), JsPropertyFlag_Configurable);
    JsObject* ap = realm->arrayPrototype;
    method(realm, ap, "keys", 0, arrayIterator, PrJsIterationKind_Keys);
    method(realm, ap, "entries", 0, arrayIterator, PrJsIterationKind_Entries);
    // Array.prototype.values (ecma262/#sec-array.prototype.values) is Array.prototype
    // (ecma262/#sec-array.prototype)[Symbol.iterator (ecma262/#sec-symbol.iterator)], and the iterator of every
    // arguments object.
    JsObject* values = method(realm, ap, "values", 0, arrayIterator, PrJsIterationKind_Values);
    realm->arrayValues = values;
    jsDefineOwn(heap, ap, jsWellKnownKey(heap, JsWellKnown_Iterator), jsCellValue(values), JsPropertyFlag_Hidden);

    JsObject* stringIterators = jsObjectCreate(heap, iteratorPrototype, JsObjectClass_Plain);
    realm->stringIteratorPrototype = stringIterators;
    method(realm, stringIterators, "next", 0, stringIteratorNext);
    jsDefineOwn(heap, stringIterators, jsWellKnownKey(heap, JsWellKnown_ToStringTag),
        jsCellValue(jsStringFromText(heap, "String Iterator")), JsPropertyFlag_Configurable);
    jsDefineOwn(heap, realm->stringPrototype, jsWellKnownKey(heap, JsWellKnown_Iterator),
        jsCellValue(jsNativeCreate(realm, "[Symbol.iterator]", 0, stringIterator)), JsPropertyFlag_Hidden);
}

} // namespace pr_impl
