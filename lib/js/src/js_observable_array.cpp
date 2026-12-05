// Observable arrays (js_observable_array.h). The proxy's target is an empty array, and its handler `home` an object of
// JsObjectClass_ObservableList: the backing list in `elements`, the owner in `primitive`, and the hooks in
// `nativeContext`. A hook may run script that changes the list, so each step reads the list again after a hook returns.
//
// webidl - https://webidl.spec.whatwg.org/#es-observable-array

#include "js/src/js_observable_array.h"

#include "js/src/js_api.h"
#include "js/src/js_iterator.h"
#include "js/src/js_object.h"

namespace pr_impl {

namespace {

JsInternalObject* stateOf(const JsObject* array) {
    return jsAs<JsInternalObject>(jsAs<JsInternalObject>(array)->home);
}

const PrJsObservableArrayHooks* hooksOf(const JsInternalObject* state) {
    return static_cast<const PrJsObservableArrayHooks*>(state->nativeContext);
}

// What a key of an observable array is: its length, an index of its list, or another key, which its target has.
enum {
    KeyKind_Other,
    KeyKind_Length,
    KeyKind_Index,
};
typedef uint8_t KeyKind;

KeyKind kindOf(const JsHeap* heap, JsKey key) {
    if (key.isIndex)
        return KeyKind_Index;
    return key.value == heap->nameLength ? KeyKind_Length : KeyKind_Other;
}

// Runs the delete steps for the value that the list holds at `index`
// (webidl/#observable-array-attribute-delete-an-indexed-value).
bool removeAt(JsRealm* realm, JsInternalObject* state, uint32_t index) {
    const PrJsObservableArrayHooks* hooks = hooksOf(state);
    if (hooks->remove == nullptr)
        return true;
    PrJsValue value = state->elements.data[index];
    jsScopeKeep(realm->heap, value);
    return hooks->remove(static_cast<PrJsRealm*>(realm), state->primitive, value, index);
}

// webidl/#observable-array-exotic-object-set-the-length
bool setLength(JsRealm* realm, JsInternalObject* state, PrJsValue value, bool* done) {
    double number = 0;
    if (!jsToNumber(realm, value, &number))
        return false;
    uint32_t length = jsNumberToUint32(number);
    if (double(length) != number)
        return jsThrow(realm, PrJsErrorKind_RangeError, "the length is not a valid array length");
    *done = length <= state->elements.count;
    while (*done && state->elements.count > length) {
        uint32_t index = state->elements.count - 1;
        if (!removeAt(realm, state, index))
            return false;
        if (state->elements.count == index + 1)
            state->elements.pop();
    }
    return true;
}

// webidl/#observable-array-exotic-object-set-the-indexed-value
bool setIndexed(JsRealm* realm, JsInternalObject* state, uint32_t index, PrJsValue value, bool* done) {
    *done = index <= state->elements.count;
    if (!*done)
        return true;
    const PrJsObservableArrayHooks* hooks = hooksOf(state);
    PrJsRealm* host = static_cast<PrJsRealm*>(realm);
    PrJsValue item = kJsUndefined;
    if (!hooks->convert(host, state->primitive, value, &item))
        return false;
    jsScopeKeep(realm->heap, item);
    if (index < state->elements.count && !removeAt(realm, state, index))
        return false;
    if (hooks->set != nullptr && !hooks->set(host, state->primitive, item, index))
        return false;
    jsWriteBarrier(state);
    if (index < state->elements.count)
        state->elements.data[index] = item;
    else
        state->elements.push(item);
    return true;
}

JsDescriptor dataDescriptor(PrJsValue value, bool configurable) {
    return {
        .fields = JsDescriptorField_Value | JsDescriptorField_Writable | JsDescriptorField_Enumerable |
            JsDescriptorField_Configurable,
        .writable = true,
        .enumerable = configurable,
        .configurable = configurable,
        .value = value,
        .get = kJsUndefined,
        .set = kJsUndefined,
    };
}

} // namespace

JsObject* jsObservableArrayCreate(JsRealm* realm, PrJsValue owner, const PrJsObservableArrayHooks* hooks) {
    JsHeap* heap = realm->heap;
    JsInternalObject* state = jsObjectCreateAs<JsInternalObject>(heap, nullptr, JsObjectClass_ObservableList);
    state->primitive = owner;
    state->nativeContext = const_cast<PrJsObservableArrayHooks*>(hooks);
    JsInternalObject* array = jsObjectCreateAs<JsInternalObject>(heap, nullptr, JsObjectClass_Proxy);
    array->target = jsArrayCreate(heap, realm, 0);
    array->home = state;
    array->magic = JsProxyFlag_ObservableArray;
    return array;
}

const RawArray<PrJsValue>& jsObservableArrayList(const JsObject* array) {
    return stateOf(array)->elements;
}

bool jsObservableArraySet(JsRealm* realm, JsObject* array, PrJsValue values) {
    // The sequence's values (webidl/#js-sequence), which an array keeps alive while the hooks run.
    if (jsObjectOf(values) == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the value is not a sequence");
    JsArrayObject* items = jsArrayCreate(realm->heap, realm, 0);
    JsIteratorRecord record = {};
    if (!jsGetIterator(realm, values, &record))
        return false;
    uint32_t mark = realm->heap->scope.count;
    for (bool end = false; !end; jsScopeRestore(realm->heap, mark)) {
        PrJsValue value = kJsUndefined;
        if (!jsIteratorStep(realm, record, &value, &end))
            return false;
        if (!end)
            jsArrayPush(items, value);
    }
    JsInternalObject* state = stateOf(array);
    bool done = false;
    if (!setLength(realm, state, jsNumber(0), &done))
        return false;
    for (uint32_t i = 0; i < items->elements.count; ++i) {
        if (!setIndexed(realm, state, i, items->elements.data[i], &done))
            return false;
    }
    return true;
}

// webidl/#es-observable-array-getOwnPropertyDescriptor
bool jsObservableArrayGetOwnProperty(JsRealm* realm, JsObject* array, JsKey key, JsDescriptor* out) {
    const RawArray<PrJsValue>& list = jsObservableArrayList(array);
    switch (kindOf(realm->heap, key)) {
        case KeyKind_Length:
            *out = dataDescriptor(jsNumber(list.count), false);
            return true;
        case KeyKind_Index:
            *out = key.value < list.count ? dataDescriptor(list.data[key.value], true) : JsDescriptor{};
            return true;
        default:
            return jsGetOwnProperty(realm, jsAs<JsInternalObject>(array)->target, key, out);
    }
}

// webidl/#es-observable-array-defineProperty. A descriptor takes the place of the length or an index only if it
// describes a writable data property with the attributes that the place has, and sets the value that it gives.
bool jsObservableArrayDefineOwnProperty(JsRealm* realm, JsObject* array, JsKey key, const JsDescriptor& descriptor,
        bool* done) {
    KeyKind kind = kindOf(realm->heap, key);
    if (kind == KeyKind_Other)
        return jsDefineOwnProperty(realm, jsAs<JsInternalObject>(array)->target, key, descriptor, done);
    bool attribute = kind == KeyKind_Index;     // the configurability and enumerability of the place
    *done = !descriptor.isAccessor() &&
        !(descriptor.has(JsDescriptorField_Configurable) && descriptor.configurable != attribute) &&
        !(descriptor.has(JsDescriptorField_Enumerable) && descriptor.enumerable != attribute) &&
        !(descriptor.has(JsDescriptorField_Writable) && !descriptor.writable);
    if (!*done || !descriptor.has(JsDescriptorField_Value))
        return true;
    JsInternalObject* state = stateOf(array);
    if (kind == KeyKind_Length)
        return setLength(realm, state, descriptor.value, done);
    return setIndexed(realm, state, key.value, descriptor.value, done);
}

// webidl/#es-observable-array-has
bool jsObservableArrayHas(JsRealm* realm, JsObject* array, JsKey key, bool* out) {
    switch (kindOf(realm->heap, key)) {
        case KeyKind_Length:
            *out = true;
            return true;
        case KeyKind_Index:
            *out = key.value < jsObservableArrayList(array).count;
            return true;
        default:
            return jsHasProperty(realm, jsAs<JsInternalObject>(array)->target, key, out);
    }
}

// webidl/#es-observable-array-get
bool jsObservableArrayGet(JsRealm* realm, JsObject* array, JsKey key, PrJsValue receiver, PrJsValue* out) {
    const RawArray<PrJsValue>& list = jsObservableArrayList(array);
    switch (kindOf(realm->heap, key)) {
        case KeyKind_Length:
            *out = jsNumber(list.count);
            return true;
        case KeyKind_Index:
            *out = key.value < list.count ? list.data[key.value] : kJsUndefined;
            return true;
        default:
            return jsGetFrom(realm, jsAs<JsInternalObject>(array)->target, key, receiver, out);
    }
}

// webidl/#es-observable-array-set
bool jsObservableArraySetProperty(JsRealm* realm, JsObject* array, JsKey key, PrJsValue value, PrJsValue receiver, bool* done) {
    switch (kindOf(realm->heap, key)) {
        case KeyKind_Length:
            return setLength(realm, stateOf(array), value, done);
        case KeyKind_Index:
            return setIndexed(realm, stateOf(array), key.value, value, done);
        default:
            return jsSetOrdinary(realm, jsAs<JsInternalObject>(array)->target, key, value, receiver, done);
    }
}

// webidl/#es-observable-array-deleteProperty: only the last value goes, and never the length.
bool jsObservableArrayDelete(JsRealm* realm, JsObject* array, JsKey key, bool* done) {
    JsInternalObject* state = stateOf(array);
    switch (kindOf(realm->heap, key)) {
        case KeyKind_Length:
            *done = false;
            return true;
        case KeyKind_Index: {
            uint32_t count = state->elements.count;
            *done = count != 0 && key.value == count - 1;
            if (!*done)
                return true;
            if (!removeAt(realm, state, key.value))
                return false;
            if (state->elements.count == count)
                state->elements.pop();
            return true;
        }
        default:
            return jsDeleteProperty(realm, jsAs<JsInternalObject>(array)->target, key, false, done);
    }
}

// webidl/#es-observable-array-ownKeys: the indices of the list, and then the target's keys.
bool jsObservableArrayOwnKeys(JsRealm* realm, JsObject* array, RawArray<JsKey>* out) {
    for (uint32_t i = 0; i < jsObservableArrayList(array).count; ++i)
        out->push(jsKeyIndex(i));
    return jsOwnPropertyKeys(realm, jsAs<JsInternalObject>(array)->target, out);
}

} // namespace pr_impl
