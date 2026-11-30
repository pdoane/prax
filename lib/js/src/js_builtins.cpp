// The builtins: Object, Function, Array, String, Number, Boolean, Math, the errors, Map, and the global functions.
//
// ecma262 - https://tc39.es/ecma262/

#include "js/src/js_builtins.h"

#include "pr/ascii.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/float16.h"
#include "pr/float_convert.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/random.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"
#include "pr/unicode.h"
#include "pr/unicode_normalization.h"
#include "pr/utf8.h"

#include "js/src/js_array_async.h"
#include "js/src/js_atomics.h"
#include "js/src/js_base64.h"
#include "js/src/js_bigint.h"
#include "js/src/js_collection.h"
#include "js/src/js_compiler.h"
#include "js/src/js_date.h"
#include "js/src/js_dispose.h"
#include "js/src/js_generator.h"
#include "js/src/js_interp.h"
#include "js/src/js_iterator.h"
#include "js/src/js_iterator_helpers.h"
#include "js/src/js_json.h"
#include "js/src/js_module.h"
#include "js/src/js_object.h"
#include "js/src/js_parser.h"
#include "js/src/js_promise.h"
#include "js/src/js_proxy.h"
#include "js/src/js_regexp.h"
#include "js/src/js_symbol.h"
#include "js/src/js_typed_array.h"
#include "js/src/js_weak_ref.h"

namespace pr_impl {

namespace {

bool result(JsCallInfo* call, PrJsValue value) {
    call->result = value;
    return true;
}

bool resultNumber(JsCallInfo* call, double value) {
    return result(call, jsNumber(value));
}

JsString* text(JsHeap* heap, PrStringView value) {
    return jsStringFromText(heap, value);
}

JsObject* method(JsRealm* realm, JsObject* target, PrStringView name, uint32_t length, JsNativeFn fn, uint32_t magic = 0) {
    JsObject* function = jsNativeCreate(realm, name, length, fn, magic);
    jsDefineNamed(realm, target, name, jsCellValue(function), JsPropertyFlag_Hidden);
    return function;
}

// Defines a constructor on the global object, whose prototype is `prototype`.
JsObject* constructor(JsRealm* realm, PrStringView name, uint32_t length, JsNativeFn fn, JsObject* prototype,
        uint32_t magic = 0) {
    JsHeap* heap = realm->heap;
    JsObject* function = jsNativeCreate(realm, name, length, fn, magic);
    function->isConstructor = true;
    jsDefineOwn(heap, function, jsKeyName(heap->namePrototype), jsCellValue(prototype), 0);
    jsDefineOwn(heap, prototype, jsKeyName(heap->nameConstructor), jsCellValue(function), JsPropertyFlag_Hidden);
    jsDefineNamed(realm, realm->global, name, jsCellValue(function), JsPropertyFlag_Hidden);
    return function;
}

// OrdinaryCreateFromConstructor's (ecma262/#sec-ordinarycreatefromconstructor) prototype: new.target's, or the current
// realm's intrinsic for a call without new, so that a class that extends a builtin makes instances of itself.
template <typename Intrinsic>
bool prototypeOf(JsCallInfo* call, Intrinsic intrinsic, JsObject** out) {
    PrJsValue newTarget = call->construct ? call->newTarget : kJsUndefined;
    return jsPrototypeFromConstructor(call->realm, newTarget, intrinsic, out);
}

// Gives a primitive's wrapper, which a constructor made, the prototype of new.target.
template <typename Intrinsic>
bool wrapperResult(JsCallInfo* call, PrJsValue primitive, Intrinsic intrinsic) {
    JsObject* proto = nullptr;
    JsObject* object = nullptr;
    if (!prototypeOf(call, intrinsic, &proto) || !jsToObject(call->realm, primitive, &object))
        return false;
    jsObjectSetProto(call->realm->heap, object, proto);
    return result(call, jsCellValue(object));
}

bool thisObject(JsCallInfo* call, JsObject** out) {
    return jsToObject(call->realm, call->receiver, out);
}

bool argNumber(JsCallInfo* call, uint32_t index, double* out) {
    return jsToNumber(call->realm, jsArg(call, index), out);
}

bool argString(JsCallInfo* call, uint32_t index, JsString** out) {
    return jsToString(call->realm, jsArg(call, index), out);
}

// The greatest length of an array-like object, which ToLength clamps to (ecma262/#sec-tolength).
constexpr uint64_t kMaxLength = (uint64_t(1) << 53) - 1;

// The greatest length of an array.
constexpr uint64_t kMaxArrayLength = 0xffffffffu;

// Reads, asks about, writes and deletes an element of an array-like object, as the builtins that loop over one do: each
// is a step, at which the heap may interrupt.
bool elementOf(JsRealm* realm, JsObject* object, uint64_t index, PrJsValue* out) {
    if (!jsCheckInterrupt(realm))
        return false;
    if (object->objectClass == JsObjectClass_Array && object->proto == realm->arrayPrototype) {
        const JsArrayObject* array = jsAs<JsArrayObject>(object);
        if (index < array->elements.count && !jsIsHole(array->elements.data[index])) {
            *out = array->elements.data[index];
            return true;
        }
    }
    return jsGet(realm, jsCellValue(object), jsKeyOfIndex(realm->heap, index), out);
}

bool hasElement(JsRealm* realm, JsObject* object, uint64_t index, bool* out) {
    return jsCheckInterrupt(realm) && jsHasProperty(realm, object, jsKeyOfIndex(realm->heap, index), out);
}

bool setElement(JsRealm* realm, JsObject* object, uint64_t index, PrJsValue value) {
    if (!jsCheckInterrupt(realm))
        return false;
    if (index < 4294967295u && jsArrayWriteElement(object, uint32_t(index), value))
        return true;
    return jsSet(realm, jsCellValue(object), jsKeyOfIndex(realm->heap, index), value, true);
}

bool deleteElement(JsRealm* realm, JsObject* object, uint64_t index) {
    bool deleted = false;
    return jsCheckInterrupt(realm) && jsDeleteProperty(realm, object, jsKeyOfIndex(realm->heap, index), true, &deleted);
}

// Moves element `from` to `to`, or deletes `to` if `from` is missing, as the builtins that shift elements do.
bool moveElement(JsRealm* realm, JsObject* object, uint64_t from, uint64_t to) {
    bool has = false;
    if (!hasElement(realm, object, from, &has))
        return false;
    if (!has)
        return deleteElement(realm, object, to);
    PrJsValue value = kJsUndefined;
    return elementOf(realm, object, from, &value) && setElement(realm, object, to, value);
}

bool setLength(JsRealm* realm, JsObject* object, uint64_t length) {
    return jsSet(realm, jsCellValue(object), jsKeyName(realm->heap->nameLength), jsNumber(double(length)), true);
}

// ArraySpeciesCreate (ecma262/#sec-arrayspeciescreate): the object that a builtin of an array returns, which the
// original's constructor's Symbol.species (ecma262/#sec-symbol.species) makes, or an array of `length` holes.
bool speciesCreate(JsCallInfo* call, JsObject* original, uint64_t length, JsObject** out) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    PrJsValue constructor = kJsUndefined;
    bool array = false;
    if (!jsIsArray(realm, jsCellValue(original), &array))
        return false;
    if (array) {
        if (!jsGet(realm, jsCellValue(original), jsKeyName(heap->nameConstructor), &constructor))
            return false;
        // Another realm's %Array% makes an array of this realm, as an array that realm made is one of this realm's
        // arrays.
        if (jsIsConstructor(constructor)) {
            JsRealm* constructorRealm = nullptr;
            if (!jsFunctionRealm(realm, jsObjectOf(constructor), &constructorRealm))
                return false;
            if (constructorRealm != realm && jsObjectOf(constructor) == constructorRealm->arrayConstructor)
                constructor = kJsUndefined;
        }
        if (jsObjectOf(constructor) != nullptr) {
            if (!jsGet(realm, constructor, jsWellKnownKey(heap, JsWellKnown_Species), &constructor))
                return false;
            if (jsIsNull(constructor))
                constructor = kJsUndefined;
        }
    }
    if (jsIsUndefined(constructor)) {
        if (length > kMaxArrayLength)
            return jsThrow(realm, PrJsErrorKind_RangeError, "invalid array length");
        *out = jsArrayCreate(heap, realm, uint32_t(length));
        return true;
    }
    if (!jsIsConstructor(constructor))
        return jsThrow(realm, PrJsErrorKind_TypeError, "Symbol.species is not a constructor");
    PrJsValue size = jsNumber(double(length));
    PrJsValue made = kJsUndefined;
    if (!jsConstruct(realm, constructor, &size, 1, constructor, &made))
        return false;
    *out = jsObjectOf(made);
    if (*out == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "Symbol.species made what is not an object");
    return true;
}

// CreateDataPropertyOrThrow (ecma262/#sec-createdatapropertyorthrow) of an element.
bool createElement(JsRealm* realm, JsObject* object, uint64_t index, PrJsValue value) {
    return jsCreateDataProperty(realm, object, jsKeyOfIndex(realm->heap, index), value);
}

// A relative index argument of slice and its kin: negative from the end, clamped to [0, length].
bool relativeIndex(JsCallInfo* call, uint32_t argument, uint64_t length, uint64_t fallback, uint64_t* out) {
    PrJsValue value = jsArg(call, argument);
    if (jsIsUndefined(value)) {
        *out = fallback;
        return true;
    }
    double number = 0;
    if (!jsToNumber(call->realm, value, &number))
        return false;
    number = jsToIntegerOrInfinity(number);
    if (number < 0)
        number = number + double(length) < 0 ? 0 : number + double(length);
    *out = number > double(length) ? length : uint64_t(number);
    return true;
}

bool callableArg(JsCallInfo* call, uint32_t index, PrJsValue* out) {
    PrJsValue value = jsArg(call, index);
    JsObject* function = jsObjectOf(value);
    if (function == nullptr || !jsIsCallable(function))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the argument is not a function");
    *out = value;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Object

// Object (ecma262/#sec-object-value).
bool objectConstruct(JsCallInfo* call) {
    // A subclass's construction makes a plain object of its own prototype, whatever the argument.
    if (call->construct && call->newTarget.bits != jsCellValue(call->callee).bits) {
        JsObject* proto = nullptr;
        return prototypeOf(call, [](const JsRealm* r) { return r->objectPrototype; }, &proto) &&
            result(call, jsCellValue(jsObjectCreate(call->heap, proto, JsObjectClass_Plain)));
    }
    PrJsValue value = jsArg(call, 0);
    if (jsIsNullish(value))
        return result(call, jsCellValue(jsObjectCreate(call->heap, call->realm->objectPrototype, JsObjectClass_Plain)));
    JsObject* object = nullptr;
    return jsToObject(call->realm, value, &object) && result(call, jsCellValue(object));
}

// HasOwnProperty (ecma262/#sec-hasownproperty), through the object's [[GetOwnProperty]].
bool hasOwn(JsRealm* realm, JsObject* object, JsKey key, bool* out) {
    JsDescriptor descriptor = {};
    if (!jsGetOwnProperty(realm, object, key, &descriptor))
        return false;
    *out = descriptor.fields != 0;
    return true;
}

// Object.prototype.hasOwnProperty (ecma262/#sec-object.prototype.hasownproperty).
bool objectHasOwnProperty(JsCallInfo* call) {
    JsKey key = {};
    JsObject* object = nullptr;
    bool has = false;
    return jsToPropertyKey(call->realm, jsArg(call, 0), &key) && thisObject(call, &object) &&
        hasOwn(call->realm, object, key, &has) && result(call, jsBool(has));
}

// Object.hasOwn (ecma262/#sec-object.hasown).
bool objectHasOwn(JsCallInfo* call) {
    JsKey key = {};
    JsObject* object = nullptr;
    bool has = false;
    return jsToObject(call->realm, jsArg(call, 0), &object) && jsToPropertyKey(call->realm, jsArg(call, 1), &key) &&
        hasOwn(call->realm, object, key, &has) && result(call, jsBool(has));
}

// Object.prototype.isPrototypeOf (ecma262/#sec-object.prototype.isprototypeof).
bool objectIsPrototypeOf(JsCallInfo* call) {
    JsObject* value = jsObjectOf(jsArg(call, 0));
    if (value == nullptr)
        return result(call, jsBool(false));
    JsObject* object = nullptr;
    if (!thisObject(call, &object))
        return false;
    for (JsObject* o = value;;) {
        if (!jsGetPrototypeOf(call->realm, o, &o))
            return false;
        if (o == nullptr || o == object)
            return result(call, jsBool(o != nullptr));
    }
}

// Object.prototype.propertyIsEnumerable (ecma262/#sec-object.prototype.propertyisenumerable).
bool objectPropertyIsEnumerable(JsCallInfo* call) {
    JsKey key = {};
    JsObject* object = nullptr;
    JsDescriptor descriptor = {};
    return jsToPropertyKey(call->realm, jsArg(call, 0), &key) && thisObject(call, &object) &&
        jsGetOwnProperty(call->realm, object, key, &descriptor) &&
        result(call, jsBool(descriptor.fields != 0 && descriptor.enumerable));
}

// Object.prototype.toString (ecma262/#sec-object.prototype.tostring).
bool objectToString(JsCallInfo* call) {
    PrJsValue value = call->receiver;
    PrStringView tag = "Object";
    if (jsIsUndefined(value)) {
        tag = "Undefined";
    } else if (jsIsNull(value)) {
        tag = "Null";
    } else {
        JsObject* object = nullptr;
        bool array = false;
        if (!jsToObject(call->realm, value, &object) || !jsIsArray(call->realm, jsCellValue(object), &array))
            return false;
        if (array) {
            tag = "Array";
        } else if (jsIsCallable(object)) {
            tag = "Function";
        } else {
            switch (object->objectClass) {
                case JsObjectClass_Error:
                    tag = "Error";
                    break;
                case JsObjectClass_Date:
                    tag = "Date";
                    break;
                case JsObjectClass_Arguments:
                case JsObjectClass_MappedArguments:
                    tag = "Arguments";
                    break;
                case JsObjectClass_Boolean:
                    tag = "Boolean";
                    break;
                case JsObjectClass_Number:
                    tag = "Number";
                    break;
                case JsObjectClass_String:
                    tag = "String";
                    break;
                case JsObjectClass_RegExp:
                    tag = "RegExp";
                    break;
                default:
                    break;
            }
        }
    }
    JsString* tagString = text(call->heap, tag);
    if (!jsIsNullish(value)) {
        PrJsValue own = kJsUndefined;
        if (!jsGet(call->realm, value, jsWellKnownKey(call->heap, JsWellKnown_ToStringTag), &own))
            return false;
        if (JsString* string = jsStringOf(own))
            tagString = string;
    }
    return result(call, jsCellValue(jsStringAffix(call->heap, "[object ", tagString, "]")));
}

// Object.prototype.valueOf (ecma262/#sec-object.prototype.valueof).
bool objectValueOf(JsCallInfo* call) {
    JsObject* object = nullptr;
    return thisObject(call, &object) && result(call, jsCellValue(object));
}

// Object.prototype.toLocaleString (ecma262/#sec-object.prototype.tolocalestring).
bool objectToLocaleString(JsCallInfo* call) {
    PrJsValue method = kJsUndefined;
    if (!jsGet(call->realm, call->receiver, jsKeyName(call->heap->nameToString), &method))
        return false;
    return jsCall(call->realm, method, call->receiver, nullptr, 0, &call->result);
}

// Object.prototype.__defineGetter__ (ecma262/#sec-object.prototype.__defineGetter__) and __defineSetter__, of Annex B,
// by the magic: 0 for a getter, and 1 for a setter. Each defines an enumerable and configurable accessor of the
// function.
bool objectDefineAccessor(JsCallInfo* call) {
    JsObject* object = nullptr;
    if (!jsToObject(call->realm, call->receiver, &object))
        return false;
    PrJsValue function = jsArg(call, 1);
    JsObject* callable = jsObjectOf(function);
    if (callable == nullptr || !jsIsCallable(callable))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the accessor is not a function");
    JsKey key = {};
    if (!jsToPropertyKey(call->realm, jsArg(call, 0), &key))
        return false;
    bool getter = call->callee->magic == 0;
    JsDescriptor descriptor = {
        .fields =
            JsDescriptorFields((getter ? JsDescriptorField_Get : JsDescriptorField_Set) | JsDescriptorField_Enumerable |
                JsDescriptorField_Configurable),
        .writable = false,
        .enumerable = true,
        .configurable = true,
        .value = kJsUndefined,
        .get = getter ? function : kJsUndefined,
        .set = getter ? kJsUndefined : function,
    };
    return jsDefinePropertyOrThrow(call->realm, object, key, descriptor) && result(call, kJsUndefined);
}

// Object.prototype.__lookupGetter__ (ecma262/#sec-object.prototype.__lookupGetter__) and __lookupSetter__, of Annex B,
// by the magic: the getter or the setter of the accessor that the object or its prototypes have first, or undefined.
bool objectLookupAccessor(JsCallInfo* call) {
    JsObject* object = nullptr;
    JsKey key = {};
    if (!jsToObject(call->realm, call->receiver, &object) || !jsToPropertyKey(call->realm, jsArg(call, 0), &key))
        return false;
    while (object != nullptr) {
        // A proxy's traps can unlink the object from the chain that reached it, so the scope keeps it.
        jsScopeKeep(call->heap, jsCellValue(object));
        JsDescriptor descriptor = {};
        if (!jsGetOwnProperty(call->realm, object, key, &descriptor))
            return false;
        if (descriptor.fields != 0) {
            if (!descriptor.isAccessor())
                return result(call, kJsUndefined);
            return result(call, call->callee->magic == 0 ? descriptor.get : descriptor.set);
        }
        if (!jsGetPrototypeOf(call->realm, object, &object))
            return false;
    }
    return result(call, kJsUndefined);
}

// Object.prototype.__proto__'s (ecma262/#sec-object.prototype.__proto__) getter and setter, of Annex B.
bool objectProtoGetter(JsCallInfo* call) {
    JsObject* object = nullptr;
    JsObject* proto = nullptr;
    return jsToObject(call->realm, call->receiver, &object) && jsGetPrototypeOf(call->realm, object, &proto) &&
        result(call, proto != nullptr ? jsCellValue(proto) : kJsNull);
}

bool objectProtoSetter(JsCallInfo* call) {
    if (jsIsNullish(call->receiver))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "__proto__ is set on an object");
    PrJsValue proto = jsArg(call, 0);
    JsObject* object = jsObjectOf(call->receiver);
    if ((!jsIsNull(proto) && jsObjectOf(proto) == nullptr) || object == nullptr)
        return result(call, kJsUndefined);
    bool done = false;
    if (!jsSetPrototypeOf(call->realm, object, jsObjectOf(proto), &done))
        return false;
    if (!done)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the object's prototype cannot change");
    return result(call, kJsUndefined);
}

bool objectArgument(JsCallInfo* call, uint32_t index, JsObject** out) {
    *out = jsObjectOf(jsArg(call, index));
    if (*out == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the argument is not an object");
    return true;
}

PrJsValue keyValue(JsHeap* heap, JsKey key) {
    return jsKeyValue(heap, key);
}

// Object.keys (ecma262/#sec-object.keys), Object.values (ecma262/#sec-object.values) and Object.entries
// (ecma262/#sec-object.entries), by the magic: 0, 1 and 2. EnumerableOwnProperties
// (ecma262/#sec-enumerableownproperties) reads each key's descriptor, and then its value, in turn.
bool objectKeys(JsCallInfo* call) {
    JsObject* object = nullptr;
    if (!jsToObject(call->realm, jsArg(call, 0), &object))
        return false;
    RawArray<JsKey> keys{};
    bool ok = jsOwnPropertyKeys(call->realm, object, &keys);
    JsObject* array = jsArrayCreate(call->heap, call->realm, 0);
    for (uint32_t i = 0; i < keys.count && ok; ++i) {
        JsKey key = keys.data[i];
        JsDescriptor descriptor = {};
        if ((!key.isIndex && jsNameIsSymbol(key.value)) ||
                !(ok = jsGetOwnProperty(call->realm, object, key, &descriptor)) ||
                descriptor.fields == 0 || !descriptor.enumerable)
            continue;
        PrJsValue name = keyValue(call->heap, key);
        if (call->callee->magic == 0) {
            jsArrayPush(array, name);
            continue;
        }
        PrJsValue value = kJsUndefined;
        ok = jsGet(call->realm, jsCellValue(object), key, &value);
        if (call->callee->magic == 1) {
            jsArrayPush(array, value);
        } else {
            JsObject* entry = jsArrayCreate(call->heap, call->realm, 0);
            jsArrayPush(entry, name);
            jsArrayPush(entry, value);
            jsArrayPush(array, jsCellValue(entry));
        }
    }
    keys.reset();
    return ok && result(call, jsCellValue(array));
}

// Object.getOwnPropertyNames (ecma262/#sec-object.getownpropertynames) and Object.getOwnPropertySymbols
// (ecma262/#sec-object.getownpropertysymbols), by the magic: 0 and 1.
bool objectGetOwnPropertyNames(JsCallInfo* call) {
    JsObject* object = nullptr;
    if (!jsToObject(call->realm, jsArg(call, 0), &object))
        return false;
    RawArray<JsKey> keys{};
    bool ok =
        jsOwnKeysFiltered(call->realm, object, call->callee->magic == 0 ? JsKeyFilter_Strings : JsKeyFilter_Symbols, &keys);
    JsObject* array = jsArrayCreate(call->heap, call->realm, 0);
    for (uint32_t i = 0; i < keys.count; ++i)
        jsArrayPush(array, keyValue(call->heap, keys.data[i]));
    keys.reset();
    return ok && result(call, jsCellValue(array));
}

// Object.fromEntries(iterable) (ecma262/#sec-object.fromentries): an object with a property for each [key, value] entry
// that the iterable gives.
bool objectFromEntries(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    PrJsValue iterable = jsArg(call, 0);
    if (jsIsNullish(iterable))
        return jsThrow(realm, PrJsErrorKind_TypeError, "fromEntries takes an iterable");
    JsObject* object = jsObjectCreate(call->heap, realm->objectPrototype, JsObjectClass_Plain);
    JsIteratorRecord record = {};
    if (!jsGetIterator(realm, iterable, &record))
        return false;
    // Each step's values are the object's once defined, which the scope then keeps no longer.
    uint32_t mark = call->heap->scope.count;
    for (;; jsScopeRestore(call->heap, mark)) {
        PrJsValue entry = kJsUndefined;
        bool done = false;
        if (!jsIteratorStep(realm, record, &entry, &done))
            return false;
        if (done)
            return result(call, jsCellValue(object));
        PrJsValue key = kJsUndefined;
        PrJsValue value = kJsUndefined;
        JsKey property = {};
        bool ok = jsObjectOf(entry) != nullptr || jsThrow(realm, PrJsErrorKind_TypeError, "an entry is not an object");
        ok = ok && jsGet(realm, entry, jsKeyIndex(0), &key) && jsGet(realm, entry, jsKeyIndex(1), &value) &&
            jsToPropertyKey(realm, key, &property) && jsCreateDataProperty(realm, object, property, value);
        if (!ok) {
            jsIteratorCloseQuietly(realm, record.iterator);
            return false;
        }
    }
}

// The groups of Object.groupBy (ecma262/#sec-object.groupby): an object with no prototype, and the call that it is made
// for.
struct ObjectGroups {
    JsCallInfo* call;
    JsObject* groups;
};

// Appends a value to the array at its property key, which an empty array starts.
bool addToObjectGroup(void* PR_NULLABLE context, PrJsValue value, PrJsValue key) {
    ObjectGroups* at = static_cast<ObjectGroups*>(context);
    JsHeap* heap = at->call->heap;
    JsKey property = {};
    if (!jsToPropertyKey(at->call->realm, key, &property))
        return false;
    JsProperty found = jsFindOwn(heap, at->groups, property);
    JsObject* group = found.value != nullptr ? jsObjectOf(*found.value) : nullptr;
    if (group == nullptr) {
        group = jsArrayCreate(heap, at->call->realm, 0);
        jsDefineOwn(heap, at->groups, property, jsCellValue(group), JsPropertyFlag_Default);
    }
    jsArrayPush(group, value);
    return true;
}

// Object.groupBy(items, callback) (ecma262/#sec-object.groupby): an object with no prototype, with an array of each
// group at its property key.
bool objectGroupBy(JsCallInfo* call) {
    PrJsValue callback = kJsUndefined;
    if (!callableArg(call, 1, &callback))
        return false;
    ObjectGroups groups = {.call = call, .groups = jsObjectCreate(call->heap, nullptr, JsObjectClass_Plain)};
    return jsGroupBy(call->realm, jsArg(call, 0), callback, addToObjectGroup, &groups) &&
        result(call, jsCellValue(groups.groups));
}

// Object.is(value1, value2) (ecma262/#sec-object.is): SameValue (ecma262/#sec-samevalue).
bool objectIs(JsCallInfo* call) {
    return result(call, jsBool(jsSameValue(jsArg(call, 0), jsArg(call, 1))));
}

// Object.getPrototypeOf (ecma262/#sec-object.getprototypeof).
bool objectGetPrototypeOf(JsCallInfo* call) {
    JsObject* object = nullptr;
    JsObject* proto = nullptr;
    return jsToObject(call->realm, jsArg(call, 0), &object) && jsGetPrototypeOf(call->realm, object, &proto) &&
        result(call, proto != nullptr ? jsCellValue(proto) : kJsNull);
}

// Object.setPrototypeOf (ecma262/#sec-object.setprototypeof).
bool objectSetPrototypeOf(JsCallInfo* call) {
    PrJsValue value = jsArg(call, 0);
    PrJsValue proto = jsArg(call, 1);
    if (jsIsNullish(value))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "Object.setPrototypeOf takes an object");
    if (!jsIsNull(proto) && jsObjectOf(proto) == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "a prototype is an object or null");
    JsObject* object = jsObjectOf(value);
    if (object == nullptr)
        return result(call, value);
    bool done = false;
    if (!jsSetPrototypeOf(call->realm, object, jsObjectOf(proto), &done))
        return false;
    return done ? result(call, value) : jsThrow(call->realm, PrJsErrorKind_TypeError, "the object's prototype cannot change");
}

// DefinePropertyOrThrow (ecma262/#sec-definepropertyorthrow) and Object.defineProperty
// (ecma262/#sec-object.defineproperty).
bool objectDefineProperty(JsCallInfo* call) {
    JsObject* object = nullptr;
    JsKey key = {};
    JsDescriptor descriptor = {};
    return objectArgument(call, 0, &object) && jsToPropertyKey(call->realm, jsArg(call, 1), &key) &&
        jsToPropertyDescriptor(call->realm, jsArg(call, 2), &descriptor) &&
        jsDefinePropertyOrThrow(call->realm, object, key, descriptor) && result(call, jsArg(call, 0));
}

// ObjectDefineProperties (ecma262/#sec-objectdefineproperties): reads every descriptor of the enumerable own
// properties, and then defines them in order.
bool defineProperties(JsRealm* realm, JsObject* object, PrJsValue properties) {
    JsObject* source = nullptr;
    if (!jsToObject(realm, properties, &source))
        return false;
    RawArray<JsKey> keys{};
    RawArray<JsKey> defined{};
    RawArray<JsDescriptor> descriptors{};
    bool ok = jsOwnPropertyKeys(realm, source, &keys);
    for (uint32_t i = 0; i < keys.count && ok; ++i) {
        JsDescriptor own = {};
        if (!(ok = jsGetOwnProperty(realm, source, keys.data[i], &own)) || own.fields == 0 || !own.enumerable)
            continue;
        PrJsValue value = kJsUndefined;
        JsDescriptor descriptor = {};
        ok = jsGet(realm, jsCellValue(source), keys.data[i], &value) &&
            jsToPropertyDescriptor(realm, value, &descriptor);
        defined.push(keys.data[i]);
        descriptors.push(descriptor);
    }
    for (uint32_t i = 0; i < defined.count && ok; ++i)
        ok = jsDefinePropertyOrThrow(realm, object, defined.data[i], descriptors.data[i]);
    keys.reset();
    defined.reset();
    descriptors.reset();
    return ok;
}

// Object.defineProperties (ecma262/#sec-object.defineproperties).
bool objectDefineProperties(JsCallInfo* call) {
    JsObject* object = nullptr;
    return objectArgument(call, 0, &object) && defineProperties(call->realm, object, jsArg(call, 1)) &&
        result(call, jsArg(call, 0));
}

// Object.create (ecma262/#sec-object.create).
bool objectCreate(JsCallInfo* call) {
    PrJsValue proto = jsArg(call, 0);
    if (!jsIsNull(proto) && jsObjectOf(proto) == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "a prototype is an object or null");
    JsObject* object = jsObjectCreate(call->heap, jsObjectOf(proto), JsObjectClass_Plain);
    call->result = jsCellValue(object);
    return jsIsUndefined(jsArg(call, 1)) || defineProperties(call->realm, object, jsArg(call, 1));
}

// Object.getOwnPropertyDescriptor (ecma262/#sec-object.getownpropertydescriptor).
bool objectGetOwnPropertyDescriptor(JsCallInfo* call) {
    JsObject* object = nullptr;
    JsKey key = {};
    JsDescriptor descriptor = {};
    return jsToObject(call->realm, jsArg(call, 0), &object) && jsToPropertyKey(call->realm, jsArg(call, 1), &key) &&
        jsGetOwnProperty(call->realm, object, key, &descriptor) &&
        result(call, jsFromPropertyDescriptor(call->realm, descriptor));
}

// Object.getOwnPropertyDescriptors (ecma262/#sec-object.getownpropertydescriptors).
bool objectGetOwnPropertyDescriptors(JsCallInfo* call) {
    JsObject* object = nullptr;
    if (!jsToObject(call->realm, jsArg(call, 0), &object))
        return false;
    RawArray<JsKey> keys{};
    bool ok = jsOwnPropertyKeys(call->realm, object, &keys);
    JsObject* descriptors = jsObjectCreate(call->heap, call->realm->objectPrototype, JsObjectClass_Plain);
    for (uint32_t i = 0; i < keys.count && ok; ++i) {
        JsDescriptor descriptor = {};
        ok = jsGetOwnProperty(call->realm, object, keys.data[i], &descriptor);
        if (ok && descriptor.fields != 0) {
            ok = jsCreateDataProperty(call->realm, descriptors, keys.data[i],
                jsFromPropertyDescriptor(call->realm, descriptor));
        }
    }
    keys.reset();
    return ok && result(call, jsCellValue(descriptors));
}

// Object.freeze (ecma262/#sec-object.freeze), Object.seal (ecma262/#sec-object.seal) and Object.preventExtensions
// (ecma262/#sec-object.preventextensions), by the magic: 2, 1 and 0, the level that SetIntegrityLevel sets
// (ecma262/#sec-setintegritylevel).
bool objectFreeze(JsCallInfo* call) {
    JsObject* object = jsObjectOf(jsArg(call, 0));
    if (object == nullptr)
        return result(call, jsArg(call, 0));
    return jsSetIntegrityLevel(call->realm, object, JsIntegrityLevel(call->callee->magic)) && result(call, jsArg(call, 0));
}

// Object.isFrozen (ecma262/#sec-object.isfrozen), Object.isSealed (ecma262/#sec-object.issealed) and
// Object.isExtensible (ecma262/#sec-object.isextensible), by the magic: 2, 1 and 0, the level that TestIntegrityLevel
// tests (ecma262/#sec-testintegritylevel).
bool objectIsFrozen(JsCallInfo* call) {
    JsObject* object = jsObjectOf(jsArg(call, 0));
    uint32_t level = call->callee->magic;
    if (object == nullptr)
        return result(call, jsBool(level != 0));
    JsRealm* realm = call->realm;
    bool extensible = false;
    if (!jsIsExtensible(realm, object, &extensible))
        return false;
    if (level == 0 || extensible)
        return result(call, jsBool(level == 0 && extensible));
    RawArray<JsKey> keys{};
    bool ok = jsOwnPropertyKeys(realm, object, &keys);
    bool fixed = true;
    for (uint32_t i = 0; i < keys.count && ok && fixed; ++i) {
        JsDescriptor current = {};
        ok = jsGetOwnProperty(realm, object, keys.data[i], &current);
        if (!ok || current.fields == 0)
            continue;
        fixed = !current.configurable && !(level > 1 && current.isData() && current.writable);
    }
    keys.reset();
    return ok && result(call, jsBool(fixed));
}

// Object.assign (ecma262/#sec-object.assign).
bool objectAssign(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsObject* target = nullptr;
    if (!jsToObject(realm, jsArg(call, 0), &target))
        return false;
    for (uint32_t i = 1; i < call->argc; ++i) {
        if (jsIsNullish(call->args[i]))
            continue;
        JsObject* source = nullptr;
        if (!jsToObject(realm, call->args[i], &source))
            return false;
        RawArray<JsKey> keys{};
        bool ok = jsOwnPropertyKeys(realm, source, &keys);
        for (uint32_t k = 0; k < keys.count && ok; ++k) {
            JsDescriptor descriptor = {};
            if (!(ok = jsGetOwnProperty(realm, source, keys.data[k], &descriptor)) || descriptor.fields == 0 ||
                    !descriptor.enumerable)
                continue;
            PrJsValue value = kJsUndefined;
            ok = jsGet(realm, jsCellValue(source), keys.data[k], &value) &&
                jsSet(realm, jsCellValue(target), keys.data[k], value, true);
        }
        keys.reset();
        if (!ok)
            return false;
    }
    return result(call, jsCellValue(target));
}

// ---------------------------------------------------------------------------------------------------------------------
// Function

// CreateDynamicFunction (ecma262/#sec-createdynamicfunction): a function of the arguments' text, by the magic: 0 for
// Function (ecma262/#sec-function-p1-p2-pn-body), 1 for GeneratorFunction (ecma262/#sec-generatorfunction), 2 for
// AsyncFunction, and 3 for AsyncGeneratorFunction.
bool functionConstruct(JsCallInfo* call) {
    PrRawString parameters = prRawStringEmpty();
    JsString* body = nullptr;
    for (uint32_t i = 0; i + 1 < call->argc; ++i) {
        JsString* parameter = nullptr;
        if (!jsToString(call->realm, call->args[i], &parameter)) {
            prRawStringReset(&parameters);
            return false;
        }
        PrStringView part = jsStringView(parameter);
        if (i != 0)
            prRawStringAppend(&parameters, ",");
        prRawStringAppend(&parameters, part);
    }
    if (call->argc != 0 && !jsToString(call->realm, call->args[call->argc - 1], &body)) {
        prRawStringReset(&parameters);
        return false;
    }
    PrStringView source = body != nullptr ? jsStringView(body) : PrStringView{};
    // CreateDynamicFunction's source text (ecma262/#sec-createdynamicfunction): the kind's prefix, the parameters and
    // the body.
    constexpr PrStringView kPrefixes[] = {"function", "function*", "async function", "async function*"};
    PrRawString text = prRawStringCopy(kPrefixes[call->callee->magic]);
    prRawStringAppend(&text, " anonymous(");
    uint32_t parametersAt = uint32_t(prRawStringView(&text).size);
    prRawStringAppend(&text, prRawStringView(&parameters));
    prRawStringAppend(&text, "\n) {\n");
    uint32_t bodyAt = uint32_t(prRawStringView(&text).size);
    prRawStringAppend(&text, source);
    prRawStringAppend(&text, "\n}");
    JsTree tree = {};
    JsSourceError error = {};
    JsParseFunction function = {
        .parameters = prRawStringView(&parameters),
        .generator = call->callee->magic == 1 || call->callee->magic == 3,
        .async = call->callee->magic >= 2,
        .text = prRawStringView(&text),
        .parametersAt = parametersAt,
        .bodyAt = bodyAt,
    };
    bool ok = jsParse(call->heap, source, 1, &function, &tree, &error);
    JsCode* code = ok ? jsCompile(call->realm, &tree, nullptr, &error) : nullptr;
    if (code == nullptr)
        jsThrow(call->realm, error.kind, prRawStringView(&error.message));
    else
        ok = jsRunScript(call->realm, code, &call->result);
    // The function's name is "anonymous" (ecma262/#sec-createdynamicfunction), which no binding in it names, and its
    // prototype new.target's, or the intrinsic of its kind in new.target's realm.
    if (code != nullptr && ok) {
        JsHeap* heap = call->heap;
        JsObject* made = jsObjectOf(call->result);
        jsDefineOwn(heap, made, jsKeyName(heap->nameName), jsCellValue(jsStringFromText(heap, "anonymous")),
            JsPropertyFlag_Configurable);
        uint32_t kind = call->callee->magic;
        JsObject* proto = nullptr;
        ok = prototypeOf(call, [kind](const JsRealm* r) {
            const JsObject* intrinsics[] = {
                r->functionPrototype, r->generatorFunctionPrototype,
                r->asyncFunctionPrototype, r->asyncGeneratorFunctionPrototype,
            };
            return const_cast<JsObject*>(intrinsics[kind]);
        }, &proto);
        bool done = false;
        ok = ok && jsSetPrototypeOf(call->realm, made, proto, &done);
    }
    jsTreeReset(&tree);
    jsSourceErrorReset(&error);
    prRawStringReset(&parameters);
    prRawStringReset(&text);
    return code != nullptr && ok;
}

// %ThrowTypeError% (ecma262/#sec-%throwtypeerror%).
bool throwTypeError(JsCallInfo* call) {
    return jsThrow(call->realm, PrJsErrorKind_TypeError, "the property is restricted");
}

// Function.prototype.call (ecma262/#sec-function.prototype.call).
bool functionCall(JsCallInfo* call) {
    PrJsValue receiver = jsArg(call, 0);
    uint32_t argc = call->argc > 0 ? call->argc - 1 : 0;
    return jsCall(call->realm, call->receiver, receiver, argc != 0 ? call->args + 1 : nullptr, argc, &call->result);
}

// Function.prototype.apply (ecma262/#sec-function.prototype.apply).
bool functionApply(JsCallInfo* call) {
    PrJsValue receiver = jsArg(call, 0);
    PrJsValue list = jsArg(call, 1);
    if (jsIsNullish(list))
        return jsCall(call->realm, call->receiver, receiver, nullptr, 0, &call->result);
    JsObject* array = jsObjectOf(list);
    if (array == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the arguments of apply are not an object");
    uint64_t length = 0;
    if (!jsLengthOfArrayLike(call->realm, array, &length))
        return false;
    JsHeap* heap = call->heap;
    if (!heap->stack.room(length))
        return jsThrow(call->realm, PrJsErrorKind_RangeError, "too many arguments");
    // The arguments are pushed before they are read, which runs script, and filled in place.
    uint32_t base = heap->stack.count;
    for (uint32_t i = 0; i < uint32_t(length); ++i)
        heap->stack.push(kJsUndefined);
    for (uint32_t i = 0; i < uint32_t(length); ++i) {
        PrJsValue value = kJsUndefined;
        if (!elementOf(call->realm, array, i, &value)) {
            heap->stack.count = base;
            return false;
        }
        heap->stack.data[base + i] = value;
    }
    bool ok = jsCall(call->realm, call->receiver, receiver, heap->stack.data + base, uint32_t(length), &call->result);
    heap->stack.count = base;
    return ok;
}

// Function.prototype.bind (ecma262/#sec-function.prototype.bind).
bool functionBind(JsCallInfo* call) {
    JsObject* target = jsObjectOf(call->receiver);
    if (target == nullptr || !jsIsCallable(target))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "bind's receiver is not a function");
    JsHeap* heap = call->heap;
    // BoundFunctionCreate takes the target's [[GetPrototypeOf]], which a proxy's trap answers
    // (ecma262/#sec-boundfunctioncreate).
    JsObject* proto = nullptr;
    if (!jsGetPrototypeOf(call->realm, target, &proto))
        return false;
    if (proto != nullptr)
        heap->scope.push(proto);
    JsBoundObject* bound = jsObjectCreateAs<JsBoundObject>(heap, proto, JsObjectClass_Bound);
    bound->target = target;
    bound->primitive = jsArg(call, 0);
    for (uint32_t i = 1; i < call->argc; ++i)
        bound->elements.push(call->args[i]);
    // The target's own length, if it has one (ecma262/#sec-function.prototype.bind).
    PrJsValue length = kJsUndefined;
    JsDescriptor own = {};
    if (!jsGetOwnProperty(call->realm, target, jsKeyName(heap->nameLength), &own))
        return false;
    if (own.fields != 0 && !jsGet(call->realm, call->receiver, jsKeyName(heap->nameLength), &length))
        return false;
    double targetLength = jsIsNumber(length) ? jsToIntegerOrInfinity(jsNumberOf(length)) : 0;
    double boundLength = targetLength - (call->argc > 0 ? call->argc - 1 : 0);
    jsDefineOwn(heap, bound, jsKeyName(heap->nameLength), jsNumber(boundLength > 0 ? boundLength : 0),
        JsPropertyFlag_Configurable);
    PrJsValue name = kJsUndefined;
    if (!jsGet(call->realm, call->receiver, jsKeyName(heap->nameName), &name))
        return false;
    JsString* targetName = jsStringOf(name) != nullptr ? jsStringOf(name) : text(heap, "");
    jsDefineOwn(heap, bound, jsKeyName(heap->nameName), jsCellValue(jsStringAffix(heap, "bound ", targetName, "")),
        JsPropertyFlag_Configurable);
    return result(call, jsCellValue(bound));
}

bool functionHasInstance(JsCallInfo* call) {
    bool has = false;
    return jsOrdinaryHasInstance(call->realm, call->receiver, jsArg(call, 0), &has) && result(call, jsBool(has));
}

// The getter of Symbol.species (ecma262/#sec-symbol.species) of the constructors whose methods make their results with
// it: the receiver.
bool speciesGetter(JsCallInfo* call) {
    return result(call, call->receiver);
}

// Function.prototype.toString (ecma262/#sec-function.prototype.tostring): a function of script's source text, and
// NativeFunction's form for any other.
bool functionToString(JsCallInfo* call) {
    JsObject* function = jsObjectOf(call->receiver);
    if (function == nullptr || !jsIsCallable(function))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "toString's receiver is not a function");
    if (function->objectClass == JsObjectClass_Function) {
        const JsCode* code = jsAs<JsFunctionObject>(function)->code;
        if (code->text != nullptr && code->textEnd > code->textStart) {
            PrStringView all = jsStringView(code->text);
            PrStringView span = {all.data + code->textStart, code->textEnd - code->textStart};
            return result(call, jsCellValue(jsStringFromText(call->heap, span)));
        }
    }
    // NativeFunction's form names the function by its own name, if that is a string that it holds as data: an
    // accessor's get or set, then a PropertyName, a name that is no IdentifierName as a computed name of a string
    // literal, as a bound function's or a legacy RegExp property's is.
    JsHeap* heap = call->heap;
    JsProperty name = jsFindOwn(heap, function, jsKeyName(heap->nameName));
    PrRawString form = prRawStringCopy("function ");
    if (name.value != nullptr && (name.flags & JsPropertyFlag_Accessor) == 0 && jsStringOf(*name.value) != nullptr) {
        PrStringView text = jsStringView(jsStringOf(*name.value));
        if (prStringStartsWith(text, "get ") || prStringStartsWith(text, "set ")) {
            prRawStringAppend(&form, {text.data, 4});
            text = {text.data + 4, text.size - 4};
        }
        bool computed = text.size != 0 && text.data[0] == '[';
        if (text.size == 0 || computed || jsIsIdentifierName(text)) {
            prRawStringAppend(&form, text);
        } else {
            prRawStringAppend(&form, "[\"");
            for (size_t i = 0; i < text.size; ++i) {
                char c = text.data[i];
                if (c == '"' || c == '\\')
                    prRawStringAppend(&form, "\\");
                prRawStringAppend(&form, {&c, 1});
            }
            prRawStringAppend(&form, "\"]");
        }
    }
    prRawStringAppend(&form, "() { [native code] }");
    // A name that escapes doubles may make the form longer than a string may be.
    JsString* string = jsStringFromTextWithin(call->realm, prRawStringView(&form));
    prRawStringReset(&form);
    return string != nullptr && result(call, jsCellValue(string));
}

bool functionPrototypeCall(JsCallInfo* call) {
    return result(call, kJsUndefined);
}

// ---------------------------------------------------------------------------------------------------------------------
// Array

// Array (ecma262/#sec-array).
bool arrayConstruct(JsCallInfo* call) {
    JsHeap* heap = call->heap;
    JsObject* proto = nullptr;
    if (!prototypeOf(call, [](const JsRealm* r) { return r->arrayPrototype; }, &proto))
        return false;
    JsObject* array = nullptr;
    if (call->argc == 1 && jsIsNumber(call->args[0])) {
        double length = jsNumberOf(call->args[0]);
        // NaN fails the range, before its conversion, which is undefined.
        if (!(length >= 0 && length < 4294967296.0) || double(uint32_t(length)) != length)
            return jsThrow(call->realm, PrJsErrorKind_RangeError, "invalid array length");
        array = jsArrayCreate(heap, call->realm, uint32_t(length));
    } else {
        array = jsArrayCreate(heap, call->realm, 0);
        for (uint32_t i = 0; i < call->argc; ++i)
            jsArrayPush(array, call->args[i]);
    }
    jsObjectSetProto(call->realm->heap, array, proto);
    return result(call, jsCellValue(array));
}

// The array that Array.from (ecma262/#sec-array.from) and Array.of (ecma262/#sec-array.of) make: a construction of the
// receiver, if it is a constructor, with the length if one is known, or an array.
bool arrayFromReceiver(JsCallInfo* call, const PrJsValue* PR_NULLABLE length, JsObject** out) {
    JsRealm* realm = call->realm;
    if (jsIsConstructor(call->receiver)) {
        PrJsValue made = kJsUndefined;
        if (!jsConstruct(realm, call->receiver, length, length != nullptr ? 1 : 0, call->receiver, &made))
            return false;
        *out = jsObjectOf(made);
        return *out != nullptr || jsThrow(realm, PrJsErrorKind_TypeError, "the constructor made no object");
    }
    double count = length != nullptr ? jsNumberOf(*length) : 0;
    if (count > kMaxArrayLength)
        return jsThrow(realm, PrJsErrorKind_RangeError, "invalid array length");
    *out = jsArrayCreate(call->heap, realm, uint32_t(count));
    return true;
}

// Array.from (ecma262/#sec-array.from).
bool arrayFrom(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    PrJsValue items = jsArg(call, 0);
    PrJsValue mapper = jsArg(call, 1);
    PrJsValue receiver = jsArg(call, 2);
    JsObject* mapFunction = jsObjectOf(mapper);
    if (!jsIsUndefined(mapper) && (mapFunction == nullptr || !jsIsCallable(mapFunction)))
        return jsThrow(realm, PrJsErrorKind_TypeError, "Array.from's map is not a function");
    PrJsValue usingIterator = kJsUndefined;
    if (!jsGetMethod(realm, items, jsWellKnownKey(call->heap, JsWellKnown_Iterator), &usingIterator))
        return false;
    JsObject* array = nullptr;
    if (!jsIsUndefined(usingIterator)) {
        if (!arrayFromReceiver(call, nullptr, &array))
            return false;
        JsIteratorRecord record = {};
        PrJsValue iterator = kJsUndefined;
        if (!jsCall(realm, usingIterator, items, nullptr, 0, &iterator))
            return false;
        if (jsObjectOf(iterator) == nullptr)
            return jsThrow(realm, PrJsErrorKind_TypeError, "Symbol.iterator returned what is not an object");
        record.iterator = iterator;
        if (!jsGetNamed(realm, iterator, "next", &record.next))
            return false;
        // Each value is the array's once created, which the scope then keeps no longer.
        uint32_t mark = call->heap->scope.count;
        for (uint64_t k = 0;; ++k, jsScopeRestore(call->heap, mark)) {
            PrJsValue value = kJsUndefined;
            bool done = false;
            if (!jsIteratorStep(realm, record, &value, &done))
                return false;
            if (done)
                return setLength(realm, array, k) && result(call, jsCellValue(array));
            bool ok = true;
            if (mapFunction != nullptr) {
                PrJsValue args[2] = {value, jsNumber(double(k))};
                ok = jsCall(realm, mapper, receiver, args, 2, &value);
            }
            if (ok)
                ok = createElement(realm, array, k, value);
            if (!ok) {
                jsIteratorCloseQuietly(realm, record.iterator);
                return false;
            }
        }
    }
    JsObject* arrayLike = nullptr;
    uint64_t length = 0;
    if (!jsToObject(realm, items, &arrayLike) || !jsLengthOfArrayLike(realm, arrayLike, &length))
        return false;
    PrJsValue lengthValue = jsNumber(double(length));
    if (!arrayFromReceiver(call, &lengthValue, &array))
        return false;
    uint32_t mark = call->heap->scope.count;
    for (uint64_t k = 0; k < length; ++k, jsScopeRestore(call->heap, mark)) {
        PrJsValue value = kJsUndefined;
        if (!elementOf(realm, arrayLike, k, &value))
            return false;
        if (mapFunction != nullptr) {
            PrJsValue args[2] = {value, jsNumber(double(k))};
            if (!jsCall(realm, mapper, receiver, args, 2, &value))
                return false;
        }
        if (!createElement(realm, array, k, value))
            return false;
    }
    return setLength(realm, array, length) && result(call, jsCellValue(array));
}

// Array.of (ecma262/#sec-array.of).
bool arrayOf(JsCallInfo* call) {
    PrJsValue length = jsNumber(call->argc);
    JsObject* array = nullptr;
    if (!arrayFromReceiver(call, &length, &array))
        return false;
    for (uint32_t k = 0; k < call->argc; ++k) {
        if (!createElement(call->realm, array, k, call->args[k]))
            return false;
    }
    return setLength(call->realm, array, call->argc) && result(call, jsCellValue(array));
}

// Array.isArray (ecma262/#sec-array.isarray).
bool arrayIsArray(JsCallInfo* call) {
    bool array = false;
    return jsIsArray(call->realm, jsArg(call, 0), &array) && result(call, jsBool(array));
}

// Array.prototype.push (ecma262/#sec-array.prototype.push).
bool arrayPush(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length))
        return false;
    // Elements that are the array's storage, which no setter on the prototype chain answers, take the values in place.
    if (jsArrayElementsAreStorage(object) && length + call->argc <= kMaxArrayLength) {
        JsArrayObject* array = jsAs<JsArrayObject>(object);
        for (uint32_t i = 0; i < call->argc; ++i)
            jsArrayPush(array, call->args[i]);
        return resultNumber(call, array->length);
    }
    if (length + call->argc > kMaxLength)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "push would pass the greatest length");
    for (uint32_t i = 0; i < call->argc; ++i) {
        if (!setElement(call->realm, object, length + i, call->args[i]))
            return false;
    }
    return setLength(call->realm, object, length + call->argc) && resultNumber(call, double(length + call->argc));
}

// Array.prototype.pop (ecma262/#sec-array.prototype.pop).
bool arrayPop(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length))
        return false;
    if (length == 0)
        return setLength(call->realm, object, 0) && result(call, kJsUndefined);
    if (jsArrayElementsAreStorage(object)) {
        PrJsValue last = jsAs<JsArrayObject>(object)->elements.data[length - 1];
        jsArraySetLength(object, uint32_t(length - 1));
        return result(call, jsIsHole(last) ? kJsUndefined : last);
    }
    PrJsValue last = kJsUndefined;
    return elementOf(call->realm, object, length - 1, &last) && deleteElement(call->realm, object, length - 1) &&
        setLength(call->realm, object, length - 1) && result(call, last);
}

// Array.prototype.shift (ecma262/#sec-array.prototype.shift).
bool arrayShift(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length))
        return false;
    if (length == 0)
        return setLength(call->realm, object, 0) && result(call, kJsUndefined);
    if (jsArrayElementsAreStorage(object)) {
        PrJsValue* elements = jsAs<JsArrayObject>(object)->elements.data;
        PrJsValue first = elements[0];
        prMemMove(elements, elements + 1, size_t(length - 1) * sizeof(PrJsValue));
        jsArraySetLength(object, uint32_t(length - 1));
        return result(call, jsIsHole(first) ? kJsUndefined : first);
    }
    PrJsValue first = kJsUndefined;
    if (!elementOf(call->realm, object, 0, &first))
        return false;
    for (uint64_t i = 1; i < length; ++i) {
        if (!moveElement(call->realm, object, i, i - 1))
            return false;
    }
    return deleteElement(call->realm, object, length - 1) && setLength(call->realm, object, length - 1) && result(call, first);
}

// Array.prototype.unshift (ecma262/#sec-array.prototype.unshift).
bool arrayUnshift(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length))
        return false;
    uint32_t count = call->argc;
    if (count != 0 && length + count <= kMaxArrayLength && jsArrayElementsAreStorage(object)) {
        JsArrayObject* array = jsAs<JsArrayObject>(object);
        jsWriteBarrier(array);
        uint32_t old = uint32_t(length);
        array->elements.resize(old + count);
        PrJsValue* elements = array->elements.data;
        prMemMove(elements + count, elements, size_t(old) * sizeof(PrJsValue));
        prMemCopy(elements, call->args, size_t(count) * sizeof(PrJsValue));
        array->length = old + count;
        return resultNumber(call, double(old + count));
    }
    if (count != 0) {
        if (length + count > kMaxLength)
            return jsThrow(call->realm, PrJsErrorKind_TypeError, "unshift would pass the greatest length");
        for (uint64_t i = length; i-- > 0;) {
            if (!moveElement(call->realm, object, i, i + count))
                return false;
        }
        for (uint32_t i = 0; i < count; ++i) {
            if (!setElement(call->realm, object, i, call->args[i]))
                return false;
        }
    }
    return setLength(call->realm, object, length + count) && resultNumber(call, double(length + count));
}

// Array.prototype.slice (ecma262/#sec-array.prototype.slice).
bool arraySlice(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    uint64_t start = 0;
    uint64_t end = 0;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length) ||
            !relativeIndex(call, 0, length, 0, &start) || !relativeIndex(call, 1, length, length, &end))
        return false;
    JsObject* array = nullptr;
    if (!speciesCreate(call, object, end > start ? end - start : 0, &array))
        return false;
    uint64_t n = 0;
    for (uint64_t i = start; i < end; ++i, ++n) {
        bool has = false;
        if (!hasElement(call->realm, object, i, &has))
            return false;
        if (!has)
            continue;
        PrJsValue value = kJsUndefined;
        if (!elementOf(call->realm, object, i, &value) || !createElement(call->realm, array, n, value))
            return false;
    }
    return setLength(call->realm, array, n) && result(call, jsCellValue(array));
}

// Array.prototype.splice (ecma262/#sec-array.prototype.splice).
bool arraySplice(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsObject* object = nullptr;
    uint64_t length = 0;
    uint64_t start = 0;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(realm, object, &length) || !relativeIndex(call, 0, length, 0, &start))
        return false;
    uint64_t deleteCount = 0;
    if (call->argc == 1) {
        deleteCount = length - start;
    } else if (call->argc > 1) {
        double count = 0;
        if (!argNumber(call, 1, &count))
            return false;
        count = jsToIntegerOrInfinity(count);
        if (count > 0)
            deleteCount = count > double(length - start) ? length - start : uint64_t(count);
    }
    uint64_t insert = call->argc > 2 ? call->argc - 2 : 0;
    if (length + insert - deleteCount > kMaxLength)
        return jsThrow(realm, PrJsErrorKind_TypeError, "splice would pass the greatest length");
    JsObject* removed = nullptr;
    if (!speciesCreate(call, object, deleteCount, &removed))
        return false;
    for (uint64_t i = 0; i < deleteCount; ++i) {
        bool has = false;
        if (!hasElement(realm, object, start + i, &has))
            return false;
        PrJsValue value = kJsUndefined;
        if (has && !elementOf(realm, object, start + i, &value))
            return false;
        if (has && !createElement(realm, removed, i, value))
            return false;
    }
    if (!setLength(realm, removed, deleteCount))
        return false;
    // Making the removed array can run script, which can change the object, so its storage is checked after.
    uint64_t newLength = length - deleteCount + insert;
    if (jsArrayElementsAreStorage(object) && jsAs<JsArrayObject>(object)->length == length &&
            newLength <= kMaxArrayLength) {
        JsArrayObject* array = jsAs<JsArrayObject>(object);
        jsWriteBarrier(array);
        uint64_t tail = length - start - deleteCount;
        if (insert > deleteCount)
            array->elements.resize(uint32_t(newLength));
        PrJsValue* elements = array->elements.data;
        prMemMove(elements + start + insert, elements + start + deleteCount, size_t(tail) * sizeof(PrJsValue));
        if (insert != 0)
            prMemCopy(elements + start, call->args + 2, size_t(insert) * sizeof(PrJsValue));
        if (insert < deleteCount)
            jsArraySetLength(array, uint32_t(newLength));
        else
            array->length = uint32_t(newLength);
        return result(call, jsCellValue(removed));
    }
    // The elements after the removed ones move to where the inserted ones end, from the end that keeps each in place
    // until it moves.
    if (insert < deleteCount) {
        for (uint64_t k = start; k < length - deleteCount; ++k) {
            if (!moveElement(realm, object, k + deleteCount, k + insert))
                return false;
        }
        for (uint64_t k = length; k > length - deleteCount + insert; --k) {
            if (!deleteElement(realm, object, k - 1))
                return false;
        }
    } else if (insert > deleteCount) {
        for (uint64_t k = length - deleteCount; k > start; --k) {
            if (!moveElement(realm, object, k + deleteCount - 1, k + insert - 1))
                return false;
        }
    }
    for (uint64_t i = 0; i < insert; ++i) {
        if (!setElement(realm, object, start + i, call->args[2 + i]))
            return false;
    }
    return setLength(realm, object, length - deleteCount + insert) && result(call, jsCellValue(removed));
}

// IsConcatSpreadable (ecma262/#sec-isconcatspreadable): an object's Symbol.isConcatSpreadable
// (ecma262/#sec-symbol.isconcatspreadable), or whether it is an array.
bool isSpreadable(JsCallInfo* call, PrJsValue value, bool* out) {
    *out = false;
    JsObject* object = jsObjectOf(value);
    if (object == nullptr)
        return true;
    PrJsValue spreadable = kJsUndefined;
    if (!jsGet(call->realm, value, jsWellKnownKey(call->heap, JsWellKnown_IsConcatSpreadable), &spreadable))
        return false;
    if (!jsIsUndefined(spreadable)) {
        *out = jsToBoolean(spreadable);
        return true;
    }
    return jsIsArray(call->realm, value, out);
}

// Array.prototype.concat (ecma262/#sec-array.prototype.concat).
bool arrayConcat(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsObject* object = nullptr;
    if (!thisObject(call, &object))
        return false;
    JsObject* array = nullptr;
    if (!speciesCreate(call, object, 0, &array))
        return false;
    uint64_t n = 0;
    for (uint32_t a = 0; a <= call->argc; ++a) {
        PrJsValue item = a == 0 ? jsCellValue(object) : call->args[a - 1];
        bool spreadable = false;
        if (!isSpreadable(call, item, &spreadable))
            return false;
        if (!spreadable) {
            if (n >= kMaxLength)
                return jsThrow(realm, PrJsErrorKind_TypeError, "concat passes the greatest length");
            if (!createElement(realm, array, n++, item))
                return false;
            continue;
        }
        JsObject* source = jsObjectOf(item);
        uint64_t length = 0;
        if (!jsLengthOfArrayLike(realm, source, &length))
            return false;
        if (n + length > kMaxLength)
            return jsThrow(realm, PrJsErrorKind_TypeError, "concat passes the greatest length");
        for (uint64_t i = 0; i < length; ++i, ++n) {
            bool has = false;
            if (!hasElement(realm, source, i, &has))
                return false;
            if (!has)
                continue;
            PrJsValue value = kJsUndefined;
            if (!elementOf(realm, source, i, &value) || !createElement(realm, array, n, value))
                return false;
        }
    }
    return setLength(realm, array, n) && result(call, jsCellValue(array));
}

// Joins the first `length` elements of `object` by `separator` into the call's result, the empty string for undefined
// and null, and otherwise the string that `toString(value, &string)` makes. An object that a join of the heap is
// already joining joins to the empty string, so that the pages that print an array that holds itself print it, rather
// than recursing until the native stack runs out.
template <typename ToString>
bool joinElements(JsCallInfo* call, JsObject* object, uint64_t length, JsString* separator, ToString toString) {
    JsHeap* heap = call->heap;
    for (JsObject* joining : heap->joining) {
        if (joining == object)
            return result(call, jsCellValue(text(heap, "")));
    }
    heap->joining.push(object);
    JsStringBuilder units{.limit = heap->maxStringLength};
    bool ok = true;
    // A result past the longest string stops the joining, which then throws, and an interrupt stops it too.
    for (uint64_t i = 0; i < length && ok && !units.tooLong; ++i) {
        if (i != 0)
            units.append(separator);
        PrJsValue value = kJsUndefined;
        ok = jsCheckInterrupt(call->realm) && elementOf(call->realm, object, i, &value);
        if (!ok || jsIsNullish(value))
            continue;
        JsString* string = nullptr;
        ok = toString(value, &string);
        if (ok)
            units.append(string);
    }
    heap->joining.pop();
    if (ok)
        ok = units.finish(call->realm, &call->result);
    units.reset();
    return ok;
}

// Array.prototype.join (ecma262/#sec-array.prototype.join).
bool arrayJoin(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length))
        return false;
    JsString* separator = nullptr;
    if (jsIsUndefined(jsArg(call, 0)))
        separator = text(call->heap, ",");
    else if (!argString(call, 0, &separator))
        return false;
    return joinElements(call, object, length, separator,
        [call](PrJsValue value, JsString** string) { return jsToString(call->realm, value, string); });
}

// Array.prototype.toString (ecma262/#sec-array.prototype.tostring).
bool arrayToString(JsCallInfo* call) {
    JsObject* object = nullptr;
    if (!thisObject(call, &object))
        return false;
    PrJsValue join = kJsUndefined;
    if (!jsGetNamed(call->realm, jsCellValue(object), "join", &join))
        return false;
    JsObject* function = jsObjectOf(join);
    if (function == nullptr || !jsIsCallable(function))
        return objectToString(call);
    return jsCall(call->realm, join, jsCellValue(object), nullptr, 0, &call->result);
}

// Array.prototype.indexOf (ecma262/#sec-array.prototype.indexof), Array.prototype.lastIndexOf
// (ecma262/#sec-array.prototype.lastindexof) and Array.prototype.includes (ecma262/#sec-array.prototype.includes), by
// the magic: 0, 1 and 2.
bool arrayIndexOf(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length))
        return false;
    uint32_t kind = call->callee->magic;
    PrJsValue sought = jsArg(call, 0);
    if (length == 0)
        return kind == 2 ? result(call, jsBool(false)) : resultNumber(call, -1);
    double from = kind == 1 ? double(length) - 1 : 0;
    if (call->argc > 1) {
        if (!argNumber(call, 1, &from))
            return false;
        from = jsToIntegerOrInfinity(from);
        if (from < 0)
            from += double(length);
    }
    if (kind == 1) {
        if (from < 0)
            return resultNumber(call, -1);
        for (uint64_t i = from >= double(length) ? length : uint64_t(from) + 1; i-- > 0;) {
            bool has = false;
            PrJsValue value = kJsUndefined;
            if (!hasElement(call->realm, object, i, &has))
                return false;
            if (has && !elementOf(call->realm, object, i, &value))
                return false;
            if (has && jsStrictEquals(value, sought))
                return resultNumber(call, double(i));
        }
        return resultNumber(call, -1);
    }
    for (uint64_t i = from < 0 ? 0 : from >= double(length) ? length : uint64_t(from); i < length; ++i) {
        PrJsValue value = kJsUndefined;
        if (kind == 0) {
            bool has = false;
            if (!hasElement(call->realm, object, i, &has))
                return false;
            if (!has)
                continue;
        }
        if (!elementOf(call->realm, object, i, &value))
            return false;
        if (kind == 2 ? jsSameValueZero(value, sought) : jsStrictEquals(value, sought))
            return kind == 2 ? result(call, jsBool(true)) : resultNumber(call, double(i));
    }
    return kind == 2 ? result(call, jsBool(false)) : resultNumber(call, -1);
}

// The iteration methods, by the magic.
enum {
    Iterate_ForEach,
    Iterate_Map,
    Iterate_Filter,
    Iterate_Some,
    Iterate_Every,
    Iterate_Find,
    Iterate_FindIndex,
};
typedef uint8_t Iterate;

// Array.prototype.forEach (ecma262/#sec-array.prototype.foreach), Array.prototype.map
// (ecma262/#sec-array.prototype.map), Array.prototype.filter (ecma262/#sec-array.prototype.filter),
// Array.prototype.some (ecma262/#sec-array.prototype.some), Array.prototype.every (ecma262/#sec-array.prototype.every),
// Array.prototype.find (ecma262/#sec-array.prototype.find) and Array.prototype.findIndex
// (ecma262/#sec-array.prototype.findindex).
bool arrayIterate(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    PrJsValue callback = kJsUndefined;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length) ||
            !callableArg(call, 0, &callback))
        return false;
    uint32_t kind = call->callee->magic;
    PrJsValue receiver = jsArg(call, 1);
    JsObject* out = nullptr;
    if (kind == Iterate_Map && !speciesCreate(call, object, length, &out))
        return false;
    if (kind == Iterate_Filter && !speciesCreate(call, object, 0, &out))
        return false;
    uint64_t kept = 0;
    for (uint64_t i = 0; i < length; ++i) {
        bool has = true;
        if (kind != Iterate_Find && kind != Iterate_FindIndex && !hasElement(call->realm, object, i, &has))
            return false;
        if (!has)
            continue;
        PrJsValue args[3] = {kJsUndefined, jsNumber(double(i)), jsCellValue(object)};
        if (!elementOf(call->realm, object, i, &args[0]))
            return false;
        PrJsValue value = kJsUndefined;
        if (!jsCall(call->realm, callback, receiver, args, 3, &value))
            return false;
        bool truthy = jsToBoolean(value);
        switch (kind) {
            case Iterate_Map:
                if (!createElement(call->realm, out, i, value))
                    return false;
                break;
            case Iterate_Filter:
                if (truthy && !createElement(call->realm, out, kept++, args[0]))
                    return false;
                break;
            case Iterate_Some:
                if (truthy)
                    return result(call, jsBool(true));
                break;
            case Iterate_Every:
                if (!truthy)
                    return result(call, jsBool(false));
                break;
            case Iterate_Find:
                if (truthy)
                    return result(call, args[0]);
                break;
            case Iterate_FindIndex:
                if (truthy)
                    return resultNumber(call, double(i));
                break;
            default:
                break;
        }
    }
    switch (kind) {
        case Iterate_Map:
        case Iterate_Filter:
            return result(call, jsCellValue(out));
        case Iterate_Some:
            return result(call, jsBool(false));
        case Iterate_Every:
            return result(call, jsBool(true));
        case Iterate_FindIndex:
            return resultNumber(call, -1);
        default:
            return result(call, kJsUndefined);
    }
}

// Array.prototype.reduce (ecma262/#sec-array.prototype.reduce) and Array.prototype.reduceRight
// (ecma262/#sec-array.prototype.reduceright), by the magic: 0 and 1.
bool arrayReduce(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    PrJsValue callback = kJsUndefined;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length) ||
            !callableArg(call, 0, &callback))
        return false;
    bool right = call->callee->magic == 1;
    PrJsValue accumulator = kJsUndefined;
    bool started = call->argc > 1;
    if (started)
        accumulator = call->args[1];
    for (uint64_t n = 0; n < length; ++n) {
        uint64_t i = right ? length - 1 - n : n;
        bool has = false;
        if (!hasElement(call->realm, object, i, &has))
            return false;
        if (!has)
            continue;
        PrJsValue value = kJsUndefined;
        if (!elementOf(call->realm, object, i, &value))
            return false;
        if (!started) {
            accumulator = value;
            started = true;
            continue;
        }
        PrJsValue args[4] = {accumulator, value, jsNumber(double(i)), jsCellValue(object)};
        if (!jsCall(call->realm, callback, kJsUndefined, args, 4, &accumulator))
            return false;
    }
    if (!started)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "reduce of an empty array with no initial value");
    return result(call, accumulator);
}

// Array.prototype.reverse (ecma262/#sec-array.prototype.reverse).
bool arrayReverse(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsObject* object = nullptr;
    uint64_t length = 0;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(realm, object, &length))
        return false;
    for (uint64_t lower = 0; lower < length / 2; ++lower) {
        uint64_t upper = length - 1 - lower;
        bool hasLower = false;
        bool hasUpper = false;
        PrJsValue a = kJsUndefined;
        PrJsValue b = kJsUndefined;
        if (!hasElement(realm, object, lower, &hasLower) || (hasLower && !elementOf(realm, object, lower, &a)) ||
                !hasElement(realm, object, upper, &hasUpper) || (hasUpper && !elementOf(realm, object, upper, &b)))
            return false;
        bool ok = true;
        if (hasUpper)
            ok = setElement(realm, object, lower, b);
        else if (hasLower)
            ok = deleteElement(realm, object, lower);
        if (ok && hasLower)
            ok = setElement(realm, object, upper, a);
        else if (ok && hasUpper)
            ok = deleteElement(realm, object, upper);
        if (!ok)
            return false;
    }
    return result(call, jsCellValue(object));
}

// Array.prototype.fill (ecma262/#sec-array.prototype.fill).
bool arrayFill(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    uint64_t start = 0;
    uint64_t end = 0;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length) ||
            !relativeIndex(call, 1, length, 0, &start) || !relativeIndex(call, 2, length, length, &end))
        return false;
    for (uint64_t i = start; i < end; ++i) {
        if (!setElement(call->realm, object, i, jsArg(call, 0)))
            return false;
    }
    return result(call, jsCellValue(object));
}

// Returns whether `a` sorts after `b`, as sort compares: undefined last, then by the comparator or as strings.
bool sortAfter(JsCallInfo* call, PrJsValue comparator, PrJsValue a, PrJsValue b, bool* out) {
    if (jsIsUndefined(a) || jsIsUndefined(b)) {
        *out = jsIsUndefined(a) && !jsIsUndefined(b);
        return true;
    }
    if (!jsIsUndefined(comparator)) {
        PrJsValue args[2] = {a, b};
        PrJsValue value = kJsUndefined;
        double number = 0;
        if (!jsCall(call->realm, comparator, kJsUndefined, args, 2, &value) || !jsToNumber(call->realm, value, &number))
            return false;
        *out = number > 0;
        return true;
    }
    JsString* x = nullptr;
    JsString* y = nullptr;
    if (!jsToString(call->realm, a, &x) || !jsToString(call->realm, b, &y))
        return false;
    *out = jsStringCompare(x, y) > 0;
    return true;
}

// The comparator argument of sort and toSorted: undefined, or a function.
bool comparatorArg(JsCallInfo* call, PrJsValue* out) {
    *out = jsArg(call, 0);
    JsObject* function = jsObjectOf(*out);
    if (!jsIsUndefined(*out) && (function == nullptr || !jsIsCallable(function)))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the comparator is not a function");
    return true;
}

// SortIndexedProperties (ecma262/#sec-sortindexedproperties): reads the object's elements onto the heap's stack, where
// the comparator's collections see them, from `base` on: each element if `holes` reads a missing one as undefined, and
// only the present ones otherwise. Then sorts them by a stable merge of runs, which stops at the first exception, with
// a scratch half after them. The caller pops the stack back to `base`.
bool sortElements(JsCallInfo* call, JsObject* object, uint64_t length, PrJsValue comparator, bool holes, uint32_t* count) {
    JsHeap* heap = call->heap;
    uint32_t present = 0;
    for (uint64_t i = 0; i < length; ++i) {
        bool has = true;
        if (!holes && !hasElement(call->realm, object, i, &has))
            return false;
        if (!has)
            continue;
        if (!heap->stack.room(2))
            return jsThrow(call->realm, PrJsErrorKind_RangeError, "the array is too long to sort");
        PrJsValue value = kJsUndefined;
        if (!elementOf(call->realm, object, i, &value))
            return false;
        heap->stack.push(value);
        ++present;
    }
    if (!heap->stack.room(present))
        return jsThrow(call->realm, PrJsErrorKind_RangeError, "the array is too long to sort");
    // The scratch half, which the collector reads with the rest of the stack, starts as undefined.
    for (uint32_t i = 0; i < present; ++i)
        heap->stack.push(kJsUndefined);
    PrJsValue* values = heap->stack.data + heap->stack.count - 2 * present;
    PrJsValue* scratch = values + present;
    for (uint32_t width = 1; width < present; width *= 2) {
        for (uint32_t left = 0; left < present; left += 2 * width) {
            uint32_t middle = left + width < present ? left + width : present;
            uint32_t right = left + 2 * width < present ? left + 2 * width : present;
            uint32_t i = left;
            uint32_t j = middle;
            uint32_t k = left;
            while (i < middle && j < right) {
                bool after = false;
                if (!sortAfter(call, comparator, values[i], values[j], &after))
                    return false;
                scratch[k++] = after ? values[j++] : values[i++];
            }
            while (i < middle)
                scratch[k++] = values[i++];
            while (j < right)
                scratch[k++] = values[j++];
            for (uint32_t m = left; m < right; ++m)
                values[m] = scratch[m];
        }
    }
    *count = present;
    return true;
}

// Array.prototype.sort (ecma262/#sec-array.prototype.sort).
bool arraySort(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    PrJsValue comparator = kJsUndefined;
    if (!comparatorArg(call, &comparator) || !thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length))
        return false;
    JsHeap* heap = call->heap;
    uint32_t base = heap->stack.count;
    uint32_t present = 0;
    bool ok = sortElements(call, object, length, comparator, false, &present);
    for (uint32_t i = 0; i < present && ok; ++i)
        ok = setElement(call->realm, object, i, heap->stack.data[base + i]);
    for (uint64_t i = present; i < length && ok; ++i)
        ok = deleteElement(call->realm, object, i);
    heap->stack.count = base;
    return ok && result(call, jsCellValue(object));
}

// ArrayCreate (ecma262/#sec-arraycreate) of a new array of `length`, whose elements a copying method writes, which
// throws a RangeError for a length past the greatest.
bool copyCreate(JsCallInfo* call, uint64_t length, JsObject** out) {
    if (length > kMaxArrayLength)
        return jsThrow(call->realm, PrJsErrorKind_RangeError, "invalid array length");
    *out = jsArrayCreate(call->heap, call->realm, uint32_t(length));
    return true;
}

// Array.prototype.toSorted (ecma262/#sec-array.prototype.tosorted): a sorted copy, which reads a missing element as
// undefined.
bool arrayToSorted(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    PrJsValue comparator = kJsUndefined;
    JsObject* copy = nullptr;
    if (!comparatorArg(call, &comparator) || !thisObject(call, &object) ||
            !jsLengthOfArrayLike(call->realm, object, &length) || !copyCreate(call, length, &copy))
        return false;
    JsHeap* heap = call->heap;
    uint32_t base = heap->stack.count;
    uint32_t count = 0;
    bool ok = sortElements(call, object, length, comparator, true, &count);
    for (uint32_t i = 0; i < count && ok; ++i)
        ok = createElement(call->realm, copy, i, heap->stack.data[base + i]);
    heap->stack.count = base;
    return ok && result(call, jsCellValue(copy));
}

// Array.prototype.toReversed (ecma262/#sec-array.prototype.toreversed): a reversed copy.
bool arrayToReversed(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    JsObject* copy = nullptr;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length) || !copyCreate(call, length, &copy))
        return false;
    for (uint64_t i = 0; i < length; ++i) {
        PrJsValue value = kJsUndefined;
        if (!elementOf(call->realm, object, length - 1 - i, &value) || !createElement(call->realm, copy, i, value))
            return false;
    }
    return result(call, jsCellValue(copy));
}

// Array.prototype.toSpliced(start, skipCount, ...items) (ecma262/#sec-array.prototype.tospliced): a copy with
// `skipCount` elements from `start` replaced by the items.
bool arrayToSpliced(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsObject* object = nullptr;
    uint64_t length = 0;
    uint64_t start = 0;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(realm, object, &length) || !relativeIndex(call, 0, length, 0, &start))
        return false;
    uint64_t skip = 0;
    if (call->argc == 1) {
        skip = length - start;
    } else if (call->argc > 1) {
        double count = 0;
        if (!argNumber(call, 1, &count))
            return false;
        count = jsToIntegerOrInfinity(count);
        if (count > 0)
            skip = count > double(length - start) ? length - start : uint64_t(count);
    }
    uint64_t insert = call->argc > 2 ? call->argc - 2 : 0;
    uint64_t newLength = length + insert - skip;
    if (newLength > kMaxLength)
        return jsThrow(realm, PrJsErrorKind_TypeError, "toSpliced would pass the greatest length");
    JsObject* copy = nullptr;
    if (!copyCreate(call, newLength, &copy))
        return false;
    uint64_t at = 0;
    for (; at < start; ++at) {
        PrJsValue value = kJsUndefined;
        if (!elementOf(realm, object, at, &value) || !createElement(realm, copy, at, value))
            return false;
    }
    for (uint64_t i = 0; i < insert; ++i) {
        if (!createElement(realm, copy, at++, call->args[2 + i]))
            return false;
    }
    for (uint64_t from = start + skip; at < newLength; ++from) {
        PrJsValue value = kJsUndefined;
        if (!elementOf(realm, object, from, &value) || !createElement(realm, copy, at++, value))
            return false;
    }
    return result(call, jsCellValue(copy));
}

// The index argument of at and with, relative to the end where it is negative. Returns false in `*inRange` for one that
// is outside the array.
bool atIndex(JsCallInfo* call, uint64_t length, uint64_t* out, bool* inRange) {
    double index = 0;
    if (!argNumber(call, 0, &index))
        return false;
    index = jsToIntegerOrInfinity(index);
    if (index < 0)
        index += double(length);
    *inRange = index >= 0 && index < double(length);
    *out = *inRange ? uint64_t(index) : 0;
    return true;
}

// Array.prototype.at (ecma262/#sec-array.prototype.at).
bool arrayAt(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    uint64_t index = 0;
    bool inRange = false;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length) ||
            !atIndex(call, length, &index, &inRange))
        return false;
    if (!inRange)
        return result(call, kJsUndefined);
    return elementOf(call->realm, object, index, &call->result);
}

// Array.prototype.with(index, value) (ecma262/#sec-array.prototype.with): a copy with the element at `index` replaced.
// Throws a RangeError for an index outside the array.
bool arrayWith(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    uint64_t index = 0;
    bool inRange = false;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length) ||
            !atIndex(call, length, &index, &inRange))
        return false;
    if (!inRange)
        return jsThrow(call->realm, PrJsErrorKind_RangeError, "the index is outside the array");
    JsObject* copy = nullptr;
    if (!copyCreate(call, length, &copy))
        return false;
    for (uint64_t i = 0; i < length; ++i) {
        PrJsValue value = jsArg(call, 1);
        if ((i != index && !elementOf(call->realm, object, i, &value)) || !createElement(call->realm, copy, i, value))
            return false;
    }
    return result(call, jsCellValue(copy));
}

// Array.prototype.findLast (ecma262/#sec-array.prototype.findlast) and Array.prototype.findLastIndex
// (ecma262/#sec-array.prototype.findlastindex), by the magic: 0 and 1. Each reads from the end, missing elements as
// undefined.
bool arrayFindLast(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    PrJsValue callback = kJsUndefined;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length) ||
            !callableArg(call, 0, &callback))
        return false;
    for (uint64_t i = length; i > 0; --i) {
        PrJsValue args[3] = {kJsUndefined, jsNumber(double(i - 1)), jsCellValue(object)};
        PrJsValue found = kJsUndefined;
        if (!elementOf(call->realm, object, i - 1, &args[0]) || !jsCall(call->realm, callback, jsArg(call, 1), args, 3, &found))
            return false;
        if (jsToBoolean(found))
            return result(call, call->callee->magic == 0 ? args[0] : args[1]);
    }
    return call->callee->magic == 0 ? result(call, kJsUndefined) : resultNumber(call, -1);
}

// Array.prototype.copyWithin(target, start, end) (ecma262/#sec-array.prototype.copywithin): moves the elements from
// start to end to target, in the order that keeps each in place until it moves.
bool arrayCopyWithin(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsObject* object = nullptr;
    uint64_t length = 0;
    uint64_t to = 0;
    uint64_t from = 0;
    uint64_t end = 0;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(realm, object, &length) || !relativeIndex(call, 0, length, 0, &to) ||
            !relativeIndex(call, 1, length, 0, &from) || !relativeIndex(call, 2, length, length, &end))
        return false;
    uint64_t count = end > from ? end - from : 0;
    if (count > length - to)
        count = length - to;
    bool backward = from < to && to < from + count;
    for (uint64_t i = 0; i < count; ++i) {
        uint64_t offset = backward ? count - 1 - i : i;
        if (!moveElement(realm, object, from + offset, to + offset))
            return false;
    }
    return result(call, jsCellValue(object));
}

// FlattenIntoArray (ecma262/#sec-flattenintoarray): writes the source's elements to `target` from `*at`, each mapped
// through `mapper` if it is given, and spreads each that is an array into it, to `depth` levels.
bool flattenInto(JsCallInfo* call, JsObject* target, JsObject* source, uint64_t length, uint64_t* at, double depth,
        PrJsValue mapper) {
    JsRealm* realm = call->realm;
    for (uint64_t i = 0; i < length; ++i) {
        bool has = false;
        if (!hasElement(realm, source, i, &has))
            return false;
        if (!has)
            continue;
        PrJsValue element = kJsUndefined;
        if (!elementOf(realm, source, i, &element))
            return false;
        if (!jsIsUndefined(mapper)) {
            PrJsValue args[3] = {element, jsNumber(double(i)), jsCellValue(source)};
            if (!jsCall(realm, mapper, jsArg(call, 1), args, 3, &element))
                return false;
        }
        bool spread = false;
        if (depth > 0 && !jsIsArray(realm, element, &spread))
            return false;
        if (spread) {
            JsObject* inner = jsObjectOf(element);
            uint64_t innerLength = 0;
            bool ok = jsStackLevel(realm, [&] {
                return jsLengthOfArrayLike(realm, inner, &innerLength) &&
                    flattenInto(call, target, inner, innerLength, at, depth - 1, kJsUndefined);
            });
            if (!ok)
                return false;
            continue;
        }
        if (*at >= kMaxLength)
            return jsThrow(realm, PrJsErrorKind_TypeError, "the flattened array would pass the greatest length");
        if (!createElement(realm, target, (*at)++, element))
            return false;
    }
    return true;
}

// Array.prototype.flat(depth) (ecma262/#sec-array.prototype.flat), whose depth is 1 if it is not given.
bool arrayFlat(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length))
        return false;
    double depth = 1;
    if (!jsIsUndefined(jsArg(call, 0))) {
        if (!argNumber(call, 0, &depth))
            return false;
        depth = jsToIntegerOrInfinity(depth);
        if (depth < 0)
            depth = 0;
    }
    JsObject* out = nullptr;
    uint64_t at = 0;
    return speciesCreate(call, object, 0, &out) && flattenInto(call, out, object, length, &at, depth, kJsUndefined) &&
        result(call, jsCellValue(out));
}

// Array.prototype.flatMap(callback, thisArg) (ecma262/#sec-array.prototype.flatmap): maps each element, and spreads
// each result that is an array, one level deep.
bool arrayFlatMap(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    PrJsValue mapper = kJsUndefined;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length) || !callableArg(call, 0, &mapper))
        return false;
    JsObject* out = nullptr;
    uint64_t at = 0;
    return speciesCreate(call, object, 0, &out) && flattenInto(call, out, object, length, &at, 1, mapper) &&
        result(call, jsCellValue(out));
}

// Array.prototype.toLocaleString (ecma262/#sec-array.prototype.tolocalestring): each element's toLocaleString,
// separated by commas, with the empty string for undefined and null. Each element takes the locales and the options, as
// ECMA-402 passes them (ECMA-402 #sup-array.prototype.tolocalestring), which an element without Intl ignores.
bool arrayToLocaleString(JsCallInfo* call) {
    JsObject* object = nullptr;
    uint64_t length = 0;
    if (!thisObject(call, &object) || !jsLengthOfArrayLike(call->realm, object, &length))
        return false;
    PrJsValue args[2] = {jsArg(call, 0), jsArg(call, 1)};
    return joinElements(call, object, length, text(call->heap, ","), [call, &args](PrJsValue value, JsString** string) {
        PrJsValue method = kJsUndefined;
        PrJsValue local = kJsUndefined;
        return jsGetNamed(call->realm, value, "toLocaleString", &method) &&
            jsCall(call->realm, method, value, args, 2, &local) && jsToString(call->realm, local, string);
    });
}

// ---------------------------------------------------------------------------------------------------------------------
// String

// The string of a String method's receiver: RequireObjectCoercible (ecma262/#sec-requireobjectcoercible), and then
// ToString (ecma262/#sec-tostring).
bool thisString(JsCallInfo* call, JsString** out) {
    if (jsIsNullish(call->receiver))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "a string method's receiver is undefined or null");
    return jsToString(call->realm, call->receiver, out);
}

// String (ecma262/#sec-string-constructor-string-value).
bool stringConstruct(JsCallInfo* call) {
    JsString* string = nullptr;
    if (!call->construct && call->argc != 0 && jsSymbolOf(call->args[0]) != nullptr)
        return result(call, jsCellValue(jsSymbolDescriptiveString(call->heap, jsSymbolOf(call->args[0]))));
    if (call->argc == 0)
        string = text(call->heap, "");
    else if (!argString(call, 0, &string))
        return false;
    if (!call->construct)
        return result(call, jsCellValue(string));
    return wrapperResult(call, jsCellValue(string), [](const JsRealm* r) { return r->stringPrototype; });
}

// String.fromCharCode (ecma262/#sec-string.fromcharcode).
bool stringFromCharCode(JsCallInfo* call) {
    JsStringBuilder units{};
    for (uint32_t i = 0; i < call->argc; ++i) {
        double number = 0;
        if (!jsToNumber(call->realm, call->args[i], &number)) {
            units.reset();
            return false;
        }
        int32_t value = 0;
        jsToInt32(call->realm, jsNumber(number), &value);
        units.appendUnit(uint16_t(value));
    }
    return units.finish(call->realm, &call->result);
}

// String.fromCodePoint (ecma262/#sec-string.fromcodepoint): the code points, each an integer from 0 to 0x10FFFF, which
// may be a lone surrogate.
bool stringFromCodePoint(JsCallInfo* call) {
    JsStringBuilder units{};
    for (uint32_t i = 0; i < call->argc; ++i) {
        double number = 0;
        if (!jsToNumber(call->realm, call->args[i], &number)) {
            units.reset();
            return false;
        }
        if (!(number >= 0 && number <= 0x10ffff) || number != prF64Floor(number)) {
            units.reset();
            return jsThrow(call->realm, PrJsErrorKind_RangeError, "the value is not a code point");
        }
        units.appendCodePoint(uint32_t(number));
    }
    return units.finish(call->realm, &call->result);
}

// String.raw(template, ...substitutions) (ecma262/#sec-string.raw): the template's raw strings, with the substitutions
// between them.
bool stringRaw(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsObject* cooked = nullptr;
    JsObject* raw = nullptr;
    PrJsValue rawValue = kJsUndefined;
    uint64_t count = 0;
    if (!jsToObject(realm, jsArg(call, 0), &cooked) || !jsGetNamed(realm, jsCellValue(cooked), "raw", &rawValue) ||
            !jsToObject(realm, rawValue, &raw) || !jsLengthOfArrayLike(realm, raw, &count))
        return false;
    JsStringBuilder units{};
    bool ok = true;
    for (uint64_t i = 0; i < count && ok; ++i) {
        PrJsValue segment = kJsUndefined;
        JsString* string = nullptr;
        ok = elementOf(realm, raw, i, &segment) && jsToString(realm, segment, &string);
        if (ok)
            units.append(string);
        if (ok && i + 1 < count && i + 1 < call->argc) {
            ok = jsToString(realm, call->args[i + 1], &string);
            if (ok)
                units.append(string);
        }
    }
    if (ok)
        ok = units.finish(call->realm, &call->result);
    units.reset();
    return ok;
}

// String.prototype.toString (ecma262/#sec-string.prototype.tostring) and String.prototype.valueOf
// (ecma262/#sec-string.prototype.valueof).
bool stringValueOf(JsCallInfo* call) {
    if (jsStringOf(call->receiver) != nullptr)
        return result(call, call->receiver);
    JsObject* object = jsObjectOf(call->receiver);
    if (object == nullptr || object->objectClass != JsObjectClass_String)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not a string");
    return result(call, jsAs<JsInternalObject>(object)->primitive);
}

// String.prototype.charAt (ecma262/#sec-string.prototype.charat), String.prototype.charCodeAt
// (ecma262/#sec-string.prototype.charcodeat) and String.prototype.codePointAt
// (ecma262/#sec-string.prototype.codepointat), by the magic: 0, 1 and 2.
bool stringCharAt(JsCallInfo* call) {
    JsString* string = nullptr;
    double position = 0;
    if (!thisString(call, &string) || !argNumber(call, 0, &position))
        return false;
    position = jsToIntegerOrInfinity(position);
    uint32_t kind = call->callee->magic;
    if (position < 0 || position >= string->length) {
        if (kind == 0)
            return result(call, jsCellValue(text(call->heap, "")));
        return kind == 1 ? resultNumber(call, kPrF64Nan) : result(call, kJsUndefined);
    }
    uint32_t at = uint32_t(position);
    if (kind == 0)
        return result(call, jsCellValue(jsStringSlice(call->heap, string, at, at + 1)));
    if (kind == 2)
        return resultNumber(call, jsStringCodePointAt(string, at, nullptr));
    return resultNumber(call, jsStringUnitAt(string, at));
}

// String.prototype.at(index) (ecma262/#sec-string.prototype.at): the code unit at the index, relative to the end where
// it is negative, or undefined outside the string.
bool stringAt(JsCallInfo* call) {
    JsString* string = nullptr;
    double position = 0;
    if (!thisString(call, &string) || !argNumber(call, 0, &position))
        return false;
    position = jsToIntegerOrInfinity(position);
    if (position < 0)
        position += string->length;
    if (position < 0 || position >= string->length)
        return result(call, kJsUndefined);
    uint32_t at = uint32_t(position);
    return result(call, jsCellValue(jsStringSlice(call->heap, string, at, at + 1)));
}

// String.prototype.isWellFormed (ecma262/#sec-string.prototype.iswellformed): whether the string has no lone surrogate,
// which its WTF-8 then is UTF-8.
bool stringIsWellFormed(JsCallInfo* call) {
    JsString* string = nullptr;
    if (!thisString(call, &string))
        return false;
    PrStringView view = jsStringView(string);
    return result(call, jsBool(prUtf8Validate(view) == view.size));
}

// String.prototype.toWellFormed (ecma262/#sec-string.prototype.towellformed): the string with each lone surrogate
// replaced by U+FFFD.
bool stringToWellFormed(JsCallInfo* call) {
    JsString* string = nullptr;
    if (!thisString(call, &string))
        return false;
    PrStringView view = jsStringView(string);
    if (prUtf8Validate(view) == view.size)
        return result(call, jsCellValue(string));
    JsStringBuilder units{};
    for (size_t at = 0; at < view.size;) {
        uint32_t codePoint = 0;
        at += prWtf8DecodeScalar(view, at, &codePoint);
        units.appendCodePoint(codePoint);
    }
    return units.finish(call->realm, &call->result);
}

// The string in `form`, whose text `text` holds for the caller to reset, or false after throwing a RangeError if it
// would be longer than the longest string.
bool normalizedWithin(JsRealm* realm, const JsString* string, PrUnicodeNormalForm form, PrRawString* text, JsString** out) {
    if (!prUnicodeNormalizeWithin(jsStringView(string), form, realm->heap->maxStringLength, text))
        return jsThrow(realm, PrJsErrorKind_RangeError, "the normalized string is too long");
    *out = jsStringFromTextWithin(realm, prRawStringView(text));
    return *out != nullptr;
}

// String.prototype.localeCompare(that) (ecma262/#sec-string.prototype.localecompare): an order of the strings in which
// canonically equivalent ones are equal: their NFC forms compared by code units, as the implementation without a
// locale's collation orders them.
bool stringLocaleCompare(JsCallInfo* call) {
    JsString* string = nullptr;
    JsString* that = nullptr;
    if (!thisString(call, &string) || !argString(call, 0, &that))
        return false;
    PrRawString a = prRawStringNull();
    PrRawString b = prRawStringNull();
    JsString* first = nullptr;
    JsString* second = nullptr;
    bool ok = normalizedWithin(call->realm, string, PrUnicodeNormalForm_Nfc, &a, &first) &&
        normalizedWithin(call->realm, that, PrUnicodeNormalForm_Nfc, &b, &second);
    prRawStringReset(&a);
    prRawStringReset(&b);
    if (!ok)
        return false;
    int order = jsStringCompare(first, second);
    return resultNumber(call, order < 0 ? -1 : order > 0 ? 1 : 0);
}

// String.prototype.normalize (ecma262/#sec-string.prototype.normalize): the string in the form that its argument names,
// NFC by default.
bool stringNormalize(JsCallInfo* call) {
    JsString* string = nullptr;
    if (!thisString(call, &string))
        return false;
    PrUnicodeNormalForm form = PrUnicodeNormalForm_Nfc;
    if (!jsIsUndefined(jsArg(call, 0))) {
        JsString* name = nullptr;
        if (!argString(call, 0, &name))
            return false;
        PrStringView view = jsStringView(name);
        if (view == "NFD")
            form = PrUnicodeNormalForm_Nfd;
        else if (view == "NFKC")
            form = PrUnicodeNormalForm_Nfkc;
        else if (view == "NFKD")
            form = PrUnicodeNormalForm_Nfkd;
        else if (view != "NFC")
            return jsThrow(call->realm, PrJsErrorKind_RangeError, "the form is not NFC, NFD, NFKC or NFKD");
    }
    PrRawString normalized = prRawStringNull();
    JsString* out = nullptr;
    bool ok = normalizedWithin(call->realm, string, form, &normalized, &out);
    prRawStringReset(&normalized);
    return ok && result(call, jsCellValue(out));
}

// String.prototype.indexOf (ecma262/#sec-string.prototype.indexof), String.prototype.lastIndexOf
// (ecma262/#sec-string.prototype.lastindexof), String.prototype.includes (ecma262/#sec-string.prototype.includes),
// String.prototype.startsWith (ecma262/#sec-string.prototype.startswith) and String.prototype.endsWith
// (ecma262/#sec-string.prototype.endswith), by the magic: 0 to 4.
bool stringIndexOf(JsCallInfo* call) {
    JsString* string = nullptr;
    JsString* sought = nullptr;
    uint32_t kind = call->callee->magic;
    if (!thisString(call, &string))
        return false;
    // includes, startsWith and endsWith take no RegExp.
    if (kind >= 2) {
        bool regexp = false;
        if (!jsIsRegExp(call->realm, jsArg(call, 0), &regexp))
            return false;
        if (regexp)
            return jsThrow(call->realm, PrJsErrorKind_TypeError, "the search string is a regular expression");
    }
    if (!argString(call, 0, &sought))
        return false;
    double position = kind == 1 || kind == 4 ? kPrF64Infinity : 0;
    if (!jsIsUndefined(jsArg(call, 1))) {
        if (!argNumber(call, 1, &position))
            return false;
        position = kind == 1 && position != position ? kPrF64Infinity : jsToIntegerOrInfinity(position);
    }
    double clamped = position < 0 ? 0 : position > string->length ? string->length : position;
    uint32_t at = uint32_t(clamped);
    switch (kind) {
        case 1: {
            uint32_t found = jsStringFindLast(string, sought, at);
            return resultNumber(call, found == kJsNone ? -1.0 : double(found));
        }
        case 3:
            return result(call, jsBool(jsStringMatchesAt(string, sought, at)));
        case 4:
            return result(call, jsBool(sought->length <= at && jsStringMatchesAt(string, sought, at - sought->length)));
        default: {
            uint32_t found = jsStringFind(string, sought, at);
            if (kind == 2)
                return result(call, jsBool(found != kJsNone));
            return resultNumber(call, found == kJsNone ? -1.0 : double(found));
        }
    }
}

// String.prototype.slice (ecma262/#sec-string.prototype.slice), String.prototype.substring
// (ecma262/#sec-string.prototype.substring) and String.prototype.substr (ecma262/#sec-string.prototype.substr), by the
// magic: 0, 1 and 2.
bool stringSlice(JsCallInfo* call) {
    JsString* string = nullptr;
    if (!thisString(call, &string))
        return false;
    uint32_t length = string->length;
    uint32_t kind = call->callee->magic;
    uint32_t start = 0;
    uint32_t end = length;
    if (kind == 0) {
        uint64_t from = 0;
        uint64_t to = 0;
        if (!relativeIndex(call, 0, length, 0, &from) || !relativeIndex(call, 1, length, length, &to))
            return false;
        start = uint32_t(from);
        end = uint32_t(to);
    } else {
        double a = 0;
        double b = kind == 1 ? double(length) : kPrF64Infinity;
        if (!argNumber(call, 0, &a))
            return false;
        if (!jsIsUndefined(jsArg(call, 1)) && !argNumber(call, 1, &b))
            return false;
        a = jsToIntegerOrInfinity(a);
        b = jsToIntegerOrInfinity(b);
        if (kind == 1) {
            a = a < 0 ? 0 : a > length ? length : a;
            b = b < 0 ? 0 : b > length ? length : b;
            start = uint32_t(a < b ? a : b);
            end = uint32_t(a < b ? b : a);
        } else {
            if (a < 0)
                a = a + length < 0 ? 0 : a + length;
            if (a > length)
                a = length;
            double count = b < 0 ? 0 : b;
            start = uint32_t(a);
            end = count > length - start ? length : start + uint32_t(count);
        }
    }
    if (end < start)
        end = start;
    return result(call, jsCellValue(jsStringSlice(call->heap, string, start, end)));
}

// String.prototype.toLocaleLowerCase (ecma262/#sec-string.prototype.tolocalelowercase) and
// String.prototype.toLocaleUpperCase (ecma262/#sec-string.prototype.tolocaleuppercase). String.prototype.toLowerCase
// (ecma262/#sec-string.prototype.tolowercase) and String.prototype.toUpperCase
// (ecma262/#sec-string.prototype.touppercase), by the magic: 0 and 1: the full case mapping of each code point, with
// Final_Sigma. A lone surrogate maps to itself.
bool stringCase(JsCallInfo* call) {
    JsString* string = nullptr;
    if (!thisString(call, &string))
        return false;
    bool upper = call->callee->magic == 1;
    PrStringView text = jsStringView(string);
    JsStringBuilder units{};
    for (size_t at = 0; at < text.size;) {
        uint8_t byte = uint8_t(text.data[at]);
        if (byte < 0x80) {
            char c = char(byte);
            if (upper && c >= 'a' && c <= 'z')
                c = char(c - 32);
            else if (!upper && c >= 'A' && c <= 'Z')
                c = char(c + 32);
            units.appendAscii({&c, 1});
            ++at;
            continue;
        }
        uint32_t codePoint = 0;
        uint32_t size = prWtf8Decode(text, at, &codePoint);
        at += size;
        if (codePoint >= 0xd800 && codePoint < 0xe000) {
            units.appendCodePoint(codePoint);
            continue;
        }
        uint32_t mapped[kPrUnicodeCaseMaxCodePoints];
        PrUnicodeCase target = upper ? PrUnicodeCase_Upper : PrUnicodeCase_Lower;
        uint32_t count = prUnicodeMapCase(text, at - size, target, PrLanguage_None, mapped);
        for (uint32_t i = 0; i < count; ++i)
            units.appendCodePoint(mapped[i]);
    }
    return units.finish(call->realm, &call->result);
}

// The methods of String.prototype that wrap a string in an HTML element (ecma262/#sec-string.prototype.anchor and those
// after it): each's name, the element's tag, and the attribute that the method's argument gives, if any.
struct HtmlMethod {
    PrStringView name;
    PrStringView tag;
    PrStringView attribute;
};

constexpr HtmlMethod kHtmlMethods[] = {
    {"anchor", "a", "name"}, {"big", "big", ""}, {"blink", "blink", ""}, {"bold", "b", ""}, {"fixed", "tt", ""},
    {"fontcolor", "font", "color"}, {"fontsize", "font", "size"}, {"italics", "i", ""}, {"link", "a", "href"},
    {"small", "small", ""}, {"strike", "strike", ""}, {"sub", "sub", ""}, {"sup", "sup", ""},
};

// CreateHTML (ecma262/#sec-createhtml), for the method of kHtmlMethods that the magic names: the string in an element
// of its tag, whose attribute holds the argument with its quotation marks escaped.
bool stringHtml(JsCallInfo* call) {
    const HtmlMethod& m = kHtmlMethods[call->callee->magic];
    JsString* string = nullptr;
    if (!thisString(call, &string))
        return false;
    JsStringBuilder out{};
    out.appendAscii("<");
    out.appendAscii(m.tag);
    if (m.attribute.size != 0) {
        JsString* value = nullptr;
        if (!jsToString(call->realm, jsArg(call, 0), &value)) {
            out.reset();
            return false;
        }
        out.appendAscii(" ");
        out.appendAscii(m.attribute);
        out.appendAscii("=\"");
        PrStringView text = jsStringView(value);
        size_t run = 0;
        for (size_t i = 0; i < text.size; ++i) {
            if (text.data[i] != '"')
                continue;
            out.appendText({text.data + run, i - run});
            out.appendAscii("&quot;");
            run = i + 1;
        }
        out.appendText({text.data + run, text.size - run});
        out.appendAscii("\"");
    }
    out.appendAscii(">");
    out.append(string);
    out.appendAscii("</");
    out.appendAscii(m.tag);
    out.appendAscii(">");
    return out.finish(call->realm, &call->result);
}

// String.prototype.trim (ecma262/#sec-string.prototype.trim), String.prototype.trimStart
// (ecma262/#sec-string.prototype.trimstart) and String.prototype.trimEnd (ecma262/#sec-string.prototype.trimend), by
// the magic: 0, 1 and 2.
bool stringTrim(JsCallInfo* call) {
    JsString* string = nullptr;
    if (!thisString(call, &string))
        return false;
    PrStringView text = jsStringView(string);
    PrStringView trimmed = jsTrimText(text, call->callee->magic != 2, call->callee->magic != 1);
    if (trimmed.size == text.size)
        return result(call, jsCellValue(string));
    return result(call, jsCellValue(jsStringFromText(call->heap, trimmed)));
}

// String.prototype.concat (ecma262/#sec-string.prototype.concat).
bool stringConcat(JsCallInfo* call) {
    JsString* string = nullptr;
    if (!thisString(call, &string))
        return false;
    for (uint32_t i = 0; i < call->argc; ++i) {
        JsString* next = nullptr;
        if (!jsToString(call->realm, call->args[i], &next))
            return false;
        string = jsStringConcat(call->realm, string, next);
        if (string == nullptr)
            return false;
    }
    return result(call, jsCellValue(string));
}

// String.prototype.repeat (ecma262/#sec-string.prototype.repeat).
bool stringRepeat(JsCallInfo* call) {
    JsString* string = nullptr;
    double count = 0;
    if (!thisString(call, &string) || !argNumber(call, 0, &count))
        return false;
    count = jsToIntegerOrInfinity(count);
    if (count < 0 || !prF64IsFinite(count))
        return jsThrow(call->realm, PrJsErrorKind_RangeError, "invalid repeat count");
    if (count * string->length > call->heap->maxStringLength)
        return jsThrow(call->realm, PrJsErrorKind_RangeError, "the string is too long");
    // The empty string repeated any number of times is itself.
    if (string->length == 0)
        return result(call, jsCellValue(string));
    JsStringBuilder units{};
    for (uint32_t i = 0; i < uint32_t(count); ++i)
        units.append(string);
    return units.finish(call->realm, &call->result);
}

// String.prototype.padStart (ecma262/#sec-string.prototype.padstart) and String.prototype.padEnd
// (ecma262/#sec-string.prototype.padend), by the magic: 0 and 1.
bool stringPad(JsCallInfo* call) {
    JsString* string = nullptr;
    double length = 0;
    if (!thisString(call, &string) || !argNumber(call, 0, &length))
        return false;
    // The fill string is converted only for a string that the length pads (StringPaddingBuiltinsImpl).
    length = jsToIntegerOrInfinity(length);
    if (length <= string->length)
        return result(call, jsCellValue(string));
    JsString* filler = nullptr;
    if (jsIsUndefined(jsArg(call, 1)))
        filler = text(call->heap, " ");
    else if (!argString(call, 1, &filler))
        return false;
    if (filler->length == 0)
        return result(call, jsCellValue(string));
    if (length > call->heap->maxStringLength)
        return jsThrow(call->realm, PrJsErrorKind_RangeError, "the string is too long");
    uint32_t fill = uint32_t(length) - string->length;
    JsStringBuilder units{};
    if (call->callee->magic == 1)
        units.append(string);
    for (uint32_t i = 0; i < fill / filler->length; ++i)
        units.append(filler);
    units.appendSlice(filler, 0, fill % filler->length);
    if (call->callee->magic == 0)
        units.append(string);
    return units.finish(call->realm, &call->result);
}

// ---------------------------------------------------------------------------------------------------------------------
// Number and Boolean

// Number (ecma262/#sec-number-constructor-number-value).
bool numberConstruct(JsCallInfo* call) {
    // A BigInt converts to the number nearest it, which ToNumber would refuse.
    double number = 0;
    PrJsValue numeric = jsNumber(0);
    if (call->argc != 0 && !jsToNumeric(call->realm, jsArg(call, 0), &numeric))
        return false;
    number = jsIsBigInt(numeric) ? jsBigIntToNumber(numeric) : jsNumberOf(numeric);
    if (!call->construct)
        return resultNumber(call, number);
    return wrapperResult(call, jsNumber(number), [](const JsRealm* r) { return r->numberPrototype; });
}

// ThisNumberValue (ecma262/#sec-thisnumbervalue).
bool thisNumber(JsCallInfo* call, double* out) {
    if (jsIsNumber(call->receiver)) {
        *out = jsNumberOf(call->receiver);
        return true;
    }
    JsObject* object = jsObjectOf(call->receiver);
    if (object == nullptr || object->objectClass != JsObjectClass_Number)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not a number");
    *out = jsNumberOf(jsAs<JsInternalObject>(object)->primitive);
    return true;
}

// Number.prototype.valueOf (ecma262/#sec-number.prototype.valueof).
bool numberValueOf(JsCallInfo* call) {
    double number = 0;
    return thisNumber(call, &number) && resultNumber(call, number);
}

// The digits of a finite number in a radix other than 10, the shortest that read back as it: the fraction's digits
// until they are as close to it as its precision tells, half the distance to the next double, rounded at the last; and
// the integer part's, whose digits below a double's precision, past 2^53, are zero.
struct RadixDigits {
    // The integer part fills the buffer leftward from its middle, and the fraction rightward: base 2 takes 1024 digits
    // for the largest double's integer part, and 1074 for the smallest's fraction.
    char buffer[2200];
    uint32_t first;
    uint32_t end;

    operator PrStringView() const { return {buffer + first, end - first}; }
};

RadixDigits radixDigits(double number, uint32_t radix) {
    constexpr char kChars[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    RadixDigits out = {};
    constexpr uint32_t kPoint = sizeof(out.buffer) / 2;
    bool negative = number < 0;
    double magnitude = negative ? -number : number;
    double integer = prF64Floor(magnitude);
    double fraction = magnitude - integer;
    // Half the distance to the next double, and no less than the smallest one.
    double delta = 0.5 * (prF64NextAfter(magnitude, kPrF64Infinity) - magnitude);
    double smallest = prF64NextAfter(0.0, 1.0);
    delta = delta > smallest ? delta : smallest;
    uint32_t at = kPoint;
    if (fraction >= delta) {
        out.buffer[at++] = '.';
        do {
            fraction *= radix;
            delta *= radix;
            uint32_t digit = uint32_t(fraction);
            out.buffer[at++] = kChars[digit];
            fraction -= digit;
            // A remainder past half, or at half after an odd digit, rounds up where it may: the digits that are all
            // radix - 1 carry, as far as into the integer part.
            if ((fraction > 0.5 || (fraction == 0.5 && (digit & 1) != 0)) && fraction + delta > 1) {
                for (;;) {
                    --at;
                    if (at == kPoint) {
                        integer += 1;
                        break;
                    }
                    char c = out.buffer[at];
                    uint32_t value = c > '9' ? uint32_t(c - 'a' + 10) : uint32_t(c - '0');
                    if (value + 1 < radix) {
                        out.buffer[at++] = kChars[value + 1];
                        break;
                    }
                }
                break;
            }
        } while (fraction >= delta);
    }
    out.end = at;
    // The integer part's digits from the lowest: those below the precision of a double past 2^53 are zero.
    uint32_t first = kPoint;
    while (integer / radix >= 9007199254740992.0) {
        integer /= radix;
        out.buffer[--first] = '0';
    }
    do {
        double remainder = prF64Fmod(integer, double(radix));
        out.buffer[--first] = kChars[uint32_t(remainder)];
        integer = (integer - remainder) / radix;
    } while (integer > 0);
    if (negative)
        out.buffer[--first] = '-';
    out.first = first;
    return out;
}

// Number.prototype.toString (ecma262/#sec-number.prototype.tostring) and Number.prototype.toLocaleString
// (ecma262/#sec-number.prototype.tolocalestring).
bool numberToString(JsCallInfo* call) {
    double number = 0;
    if (!thisNumber(call, &number))
        return false;
    double radix = 10;
    if (!jsIsUndefined(jsArg(call, 0)) && !argNumber(call, 0, &radix))
        return false;
    radix = jsToIntegerOrInfinity(radix);
    if (radix < 2 || radix > 36)
        return jsThrow(call->realm, PrJsErrorKind_RangeError, "the radix must be from 2 to 36");
    if (radix == 10 || !prF64IsFinite(number))
        return result(call, jsCellValue(jsNumberToString(call->heap, number)));
    return result(call, jsCellValue(text(call->heap, radixDigits(number, uint32_t(radix)))));
}

// Number.prototype.toFixed (ecma262/#sec-number.prototype.tofixed).
bool numberToFixed(JsCallInfo* call) {
    double number = 0;
    double decimals = 0;
    if (!thisNumber(call, &number) || !argNumber(call, 0, &decimals))
        return false;
    decimals = jsToIntegerOrInfinity(decimals);
    if (decimals < 0 || decimals > 100)
        return jsThrow(call->realm, PrJsErrorKind_RangeError, "toFixed's digits must be from 0 to 100");
    if (!prF64IsFinite(number) || number >= 1e21 || number <= -1e21)
        return result(call, jsCellValue(jsNumberToString(call->heap, number)));
    // |number| = 0.<digits> x 10^exponent, which places the integer digits and then `places` digits of the fraction.
    char out[kPrF64MaxExactDigits + 1];
    PrF64Digits digits = {};
    if (number != 0)
        digits = prF64FixedDigits(number, uint32_t(decimals), PrF64Rounding_TiesAway, out, sizeof(out));
    uint32_t places = uint32_t(decimals);
    RawArray<char> textBuffer{};
    if (number < 0)
        textBuffer.push('-');
    int32_t exponent = digits.count == 0 ? 0 : digits.exponent;
    if (exponent <= 0)
        textBuffer.push('0');
    for (int32_t i = 0; i < exponent; ++i)
        textBuffer.push(uint32_t(i) < digits.count ? out[i] : '0');
    if (places != 0)
        textBuffer.push('.');
    for (uint32_t i = 0; i < places; ++i) {
        int64_t at = int64_t(exponent) + i;
        textBuffer.push(at >= 0 && at < int64_t(digits.count) ? out[at] : '0');
    }
    JsString* string = text(call->heap, {textBuffer.data, textBuffer.count});
    textBuffer.reset();
    return result(call, jsCellValue(string));
}

// The exponential notation of digits d1 d2 ... dn times 10^exponent: d1, then a point and the rest if there are more,
// then e and the exponent's sign and digits.
void appendExponential(RawArray<char>* out, const char* digits, uint32_t count, int32_t exponent) {
    out->push(digits[0]);
    if (count > 1) {
        out->push('.');
        out->append(digits + 1, count - 1);
    }
    out->push('e');
    out->push(exponent < 0 ? '-' : '+');
    char decimal[12];
    size_t size = prU64FormatDecimal(uint64_t(exponent < 0 ? -int64_t(exponent) : exponent), decimal);
    out->append(decimal, uint32_t(size));
}

JsString* takeText(JsHeap* heap, RawArray<char>* chars) {
    JsString* string = text(heap, {chars->data, chars->count});
    chars->reset();
    return string;
}

// Number.prototype.toExponential(fractionDigits) (ecma262/#sec-number.prototype.toexponential): one digit before the
// point, `fractionDigits` after it, or as many as tell the number apart if it is undefined, rounded with ties away from
// zero.
bool numberToExponential(JsCallInfo* call) {
    double number = 0;
    double fraction = 0;
    if (!thisNumber(call, &number) || !argNumber(call, 0, &fraction))
        return false;
    fraction = jsToIntegerOrInfinity(fraction);
    if (!prF64IsFinite(number))
        return result(call, jsCellValue(jsNumberToString(call->heap, number)));
    if (fraction < 0 || fraction > 100)
        return jsThrow(call->realm, PrJsErrorKind_RangeError, "toExponential's digits must be from 0 to 100");
    char digits[kPrF64MaxExactDigits + 1];
    uint32_t count = 0;
    int32_t exponent = 0;
    bool shortest = jsIsUndefined(jsArg(call, 0));
    if (number == 0) {
        count = shortest ? 1 : uint32_t(fraction) + 1;
        prMemFill(digits, '0', count);
    } else if (shortest) {
        PrF64Decimal decimal = prF64ShortestDecimal(number);
        count = uint32_t(prU64FormatDecimal(decimal.digits, digits));
        exponent = decimal.exponent + int32_t(count) - 1;
    } else {
        PrF64Digits rounded = prF64SignificantDigits(number, uint32_t(fraction) + 1, PrF64Rounding_TiesAway, digits,
            sizeof(digits));
        count = rounded.count;
        exponent = rounded.exponent - 1;
    }
    RawArray<char> out = {};
    if (number < 0)
        out.push('-');
    appendExponential(&out, digits, count, exponent);
    return result(call, jsCellValue(takeText(call->heap, &out)));
}

// Number.prototype.toPrecision(precision) (ecma262/#sec-number.prototype.toprecision): `precision` significant digits,
// rounded with ties away from zero, in exponential notation where the exponent is below -6 or not below the precision,
// and otherwise in fixed notation.
bool numberToPrecision(JsCallInfo* call) {
    double number = 0;
    if (!thisNumber(call, &number))
        return false;
    if (jsIsUndefined(jsArg(call, 0)))
        return result(call, jsCellValue(jsNumberToString(call->heap, number)));
    double precision = 0;
    if (!argNumber(call, 0, &precision))
        return false;
    precision = jsToIntegerOrInfinity(precision);
    if (!prF64IsFinite(number))
        return result(call, jsCellValue(jsNumberToString(call->heap, number)));
    if (precision < 1 || precision > 100)
        return jsThrow(call->realm, PrJsErrorKind_RangeError, "toPrecision's precision must be from 1 to 100");
    uint32_t count = uint32_t(precision);
    char digits[kPrF64MaxExactDigits + 1];
    int32_t exponent = 0;
    if (number == 0) {
        prMemFill(digits, '0', count);
    } else {
        PrF64Digits rounded = prF64SignificantDigits(number, count, PrF64Rounding_TiesAway, digits, sizeof(digits));
        exponent = rounded.exponent - 1;
    }
    RawArray<char> out = {};
    if (number < 0)
        out.push('-');
    if (exponent < -6 || exponent >= int32_t(count)) {
        appendExponential(&out, digits, count, exponent);
    } else if (exponent >= 0) {
        out.append(digits, uint32_t(exponent) + 1);
        if (uint32_t(exponent) + 1 < count) {
            out.push('.');
            out.append(digits + exponent + 1, count - uint32_t(exponent) - 1);
        }
    } else {
        out.push('0');
        out.push('.');
        for (int32_t i = 0; i < -exponent - 1; ++i)
            out.push('0');
        out.append(digits, count);
    }
    return result(call, jsCellValue(takeText(call->heap, &out)));
}

// Number.isNaN (ecma262/#sec-number.isnan), Number.isFinite (ecma262/#sec-number.isfinite), Number.isInteger
// (ecma262/#sec-number.isinteger) and Number.isSafeInteger (ecma262/#sec-number.issafeinteger), by the magic: 0 to 3.
bool numberIs(JsCallInfo* call) {
    PrJsValue value = jsArg(call, 0);
    if (!jsIsNumber(value))
        return result(call, jsBool(false));
    double number = jsNumberOf(value);
    switch (call->callee->magic) {
        case 0:
            return result(call, jsBool(number != number));
        case 1:
            return result(call, jsBool(prF64IsFinite(number)));
        case 2:
            return result(call, jsBool(prF64IsFinite(number) && prF64Trunc(number) == number));
        default:
            return result(call, jsBool(prF64IsFinite(number) && prF64Trunc(number) == number &&
                prF64Abs(number) <= 9007199254740991.0));
    }
}

// Boolean (ecma262/#sec-boolean-constructor-boolean-value).
bool booleanConstruct(JsCallInfo* call) {
    PrJsValue value = jsBool(jsToBoolean(jsArg(call, 0)));
    if (!call->construct)
        return result(call, value);
    return wrapperResult(call, value, [](const JsRealm* r) { return r->booleanPrototype; });
}

// ThisBooleanValue (ecma262/#sec-thisbooleanvalue).
bool thisBoolean(JsCallInfo* call, bool* out) {
    if (jsIsBool(call->receiver)) {
        *out = call->receiver.bits == kJsTrueBits;
        return true;
    }
    JsObject* object = jsObjectOf(call->receiver);
    if (object == nullptr || object->objectClass != JsObjectClass_Boolean)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not a boolean");
    *out = jsAs<JsInternalObject>(object)->primitive.bits == kJsTrueBits;
    return true;
}

// Boolean.prototype.valueOf (ecma262/#sec-boolean.prototype.valueof).
bool booleanValueOf(JsCallInfo* call) {
    bool value = false;
    return thisBoolean(call, &value) && result(call, jsBool(value));
}

// Boolean.prototype.toString (ecma262/#sec-boolean.prototype.tostring).
bool booleanToString(JsCallInfo* call) {
    bool value = false;
    return thisBoolean(call, &value) && result(call, jsCellValue(text(call->heap, value ? "true" : "false")));
}

// ---------------------------------------------------------------------------------------------------------------------
// Math

// The functions of one number, by the magic.
enum {
    MathUnary_Abs,
    MathUnary_Acos,
    MathUnary_Asin,
    MathUnary_Atan,
    MathUnary_Ceil,
    MathUnary_Cos,
    MathUnary_Exp,
    MathUnary_Floor,
    MathUnary_Log,
    MathUnary_Round,
    MathUnary_Sin,
    MathUnary_Sqrt,
    MathUnary_Tan,
    MathUnary_Trunc,
    MathUnary_Sign,
    MathUnary_Log2,
    MathUnary_Log10,
    MathUnary_Cbrt,
    MathUnary_Fround,
    MathUnary_F16round,
    MathUnary_Log1p,
    MathUnary_Expm1,
    MathUnary_Sinh,
    MathUnary_Cosh,
    MathUnary_Tanh,
    MathUnary_Asinh,
    MathUnary_Acosh,
    MathUnary_Atanh,
    MathUnary_Clz32,
};
typedef uint8_t MathUnary;

bool mathUnary(JsCallInfo* call) {
    double x = 0;
    if (!argNumber(call, 0, &x))
        return false;
    double y = 0;
    switch (call->callee->magic) {
        case MathUnary_Abs:
            y = prF64Abs(x);
            break;
        case MathUnary_Acos:
            y = prF64Acos(x);
            break;
        case MathUnary_Asin:
            y = prF64Asin(x);
            break;
        case MathUnary_Atan:
            y = prF64Atan(x);
            break;
        case MathUnary_Ceil:
            y = prF64Ceil(x);
            break;
        case MathUnary_Cos:
            y = prF64Cos(x);
            break;
        case MathUnary_Exp:
            y = prF64Exp(x);
            break;
        case MathUnary_Floor:
            y = prF64Floor(x);
            break;
        case MathUnary_Log:
            y = prF64Log(x);
            break;
        case MathUnary_Round:
            // Halves round up, toward positive infinity, and the sign of a zero result follows x.
            if (!prF64IsFinite(x) || x == 0)
                y = x;
            else if (x > 0 && x < 0.5)
                y = 0.0;
            else if (x < 0 && x >= -0.5)
                y = -0.0;
            else
                y = prF64Floor(x) + (x - prF64Floor(x) >= 0.5 ? 1 : 0);
            break;
        case MathUnary_Sin:
            y = prF64Sin(x);
            break;
        case MathUnary_Sqrt:
            y = prF64Sqrt(x);
            break;
        case MathUnary_Tan:
            y = prF64Tan(x);
            break;
        case MathUnary_Trunc:
            y = prF64Trunc(x);
            break;
        case MathUnary_Sign:
            y = x > 0 ? 1 : x < 0 ? -1 : x;
            break;
        case MathUnary_Log2:
            y = prF64Log2(x);
            break;
        case MathUnary_Log10:
            y = prF64Log10(x);
            break;
        case MathUnary_Log1p:
            y = prF64Log1p(x);
            break;
        case MathUnary_Expm1:
            y = prF64Expm1(x);
            break;
        case MathUnary_Sinh:
            y = prF64Sinh(x);
            break;
        case MathUnary_Cosh:
            y = prF64Cosh(x);
            break;
        case MathUnary_Tanh:
            y = prF64Tanh(x);
            break;
        case MathUnary_Asinh:
            y = prF64Asinh(x);
            break;
        case MathUnary_Acosh:
            y = prF64Acosh(x);
            break;
        case MathUnary_Atanh:
            y = prF64Atanh(x);
            break;
        case MathUnary_Clz32: {
            // Math.clz32 (ecma262/#sec-math.clz32): the leading zero bits of ToUint32 of the number.
            uint32_t n = jsNumberToUint32(x);
            y = n == 0 ? 32 : double(31 - prU64HighestBit(n));
            break;
        }
        case MathUnary_Cbrt:
            y = prF64Cbrt(x);
            break;
        case MathUnary_Fround:
            y = double(float(x));
            break;
        default:
            y = double(prFloat16ToFloat(prFloat16FromDouble(x)));
            break;
    }
    return resultNumber(call, y);
}

// The sum of two numbers and its roundoff (TwoSum): `hi` + `lo` is exactly `x` + `y`.
void twoSum(double x, double y, double* hi, double* lo) {
    *hi = x + y;
    *lo = y - (*hi - x);
}

// The exact sum of finite numbers, kept as partials that do not overlap (Shewchuk's), and the multiples of 2^1024 that
// it overflows by, as tc39/proposal-math-sum's polyfill keeps them.
struct ExactSum {
    RawArray<double> partials;
    double overflow;

    void add(double x) {
        uint32_t used = 0;
        for (uint32_t i = 0; i < partials.count; ++i) {
            double y = partials.data[i];
            if (prF64Abs(x) < prF64Abs(y)) {
                double swap = x;
                x = y;
                y = swap;
            }
            double hi = 0;
            double lo = 0;
            twoSum(x, y, &hi, &lo);
            if (!prF64IsFinite(hi)) {
                double sign = hi > 0 ? 1 : -1;
                overflow += sign;
                x = (x - sign * 0x1p1023) - sign * 0x1p1023;
                if (prF64Abs(x) < prF64Abs(y)) {
                    double swap = x;
                    x = y;
                    y = swap;
                }
                twoSum(x, y, &hi, &lo);
            }
            if (lo != 0)
                partials.data[used++] = lo;
            x = hi;
        }
        partials.resize(used);
        if (x != 0)
            partials.push(x);
    }

    // The sum, rounded to the nearest number once.
    double round() {
        constexpr double kMax = 0x1.fffffffffffffp1023;
        constexpr double kHalfMaxUlp = 0x1p970;
        constexpr double kHalfRange = 0x1p1023;
        int64_t n = int64_t(partials.count) - 1;
        double hi = 0;
        double lo = 0;
        if (overflow != 0) {
            double next = n >= 0 ? partials.data[n] : 0;
            --n;
            if (prF64Abs(overflow) > 1 || (overflow > 0 && next > 0) || (overflow < 0 && next < 0))
                return overflow > 0 ? kPrF64Infinity : -kPrF64Infinity;
            // Half of each keeps the arithmetic finite.
            twoSum(overflow * kHalfRange, next / 2, &hi, &lo);
            lo *= 2;
            if (!prF64IsFinite(2 * hi)) {
                // Half an ulp below 2^1024 rounds to infinity, unless what remains takes it back below.
                bool back = n >= 0 && (hi > 0 ? partials.data[n] < 0 : partials.data[n] > 0);
                if (hi > 0)
                    return hi == kHalfRange && lo == -kHalfMaxUlp && back ? kMax : kPrF64Infinity;
                return hi == -kHalfRange && lo == kHalfMaxUlp && back ? -kMax : -kPrF64Infinity;
            }
            if (lo != 0) {
                partials.resize(uint32_t(n + 2));
                partials.data[n + 1] = lo;
                ++n;
                lo = 0;
            }
            hi *= 2;
        }
        while (n >= 0) {
            double x = hi;
            double y = partials.data[n];
            --n;
            twoSum(x, y, &hi, &lo);
            if (lo != 0)
                break;
        }
        // A roundoff of half an ulp rounds by the sign of what remains.
        if (n >= 0 && ((lo < 0 && partials.data[n] < 0) || (lo > 0 && partials.data[n] > 0))) {
            double y = lo * 2;
            double x = hi + y;
            if (x - hi == y)
                hi = x;
        }
        return hi;
    }
};

// Math.sumPrecise (tc39/proposal-math-sum/#sec-math.sumprecise): the exact sum of an iterable's numbers, rounded once,
// which is -0 for no numbers but -0s.
bool mathSumPrecise(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    PrJsValue items = jsArg(call, 0);
    if (jsIsNullish(items))
        return jsThrow(realm, PrJsErrorKind_TypeError, "sumPrecise takes an iterable");
    JsIteratorRecord record = {};
    if (!jsGetIterator(realm, items, &record))
        return false;
    enum { MinusZero, Finite, PlusInfinity, MinusInfinity, NotANumber } state = MinusZero;
    ExactSum sum = {};
    uint32_t mark = call->heap->scope.count;
    for (double count = 0;; jsScopeRestore(call->heap, mark)) {
        PrJsValue value = kJsUndefined;
        bool done = false;
        if (!jsIteratorStep(realm, record, &value, &done)) {
            sum.partials.reset();
            return false;
        }
        if (done)
            break;
        if (++count >= 9007199254740992.0 || !jsIsNumber(value)) {
            sum.partials.reset();
            jsThrow(realm, jsIsNumber(value) ? PrJsErrorKind_RangeError : PrJsErrorKind_TypeError, "sumPrecise takes numbers");
            jsIteratorCloseQuietly(realm, record.iterator);
            return false;
        }
        double n = jsNumberOf(value);
        if (state == NotANumber)
            continue;
        if (n != n)
            state = NotANumber;
        else if (n == kPrF64Infinity)
            state = state == MinusInfinity ? NotANumber : PlusInfinity;
        else if (n == -kPrF64Infinity)
            state = state == PlusInfinity ? NotANumber : MinusInfinity;
        else if (!(n == 0 && prF64SignBit(n)) && (state == MinusZero || state == Finite)) {
            state = Finite;
            sum.add(n);
        }
    }
    double total = -0.0;
    if (state == NotANumber)
        total = kPrF64Nan;
    else if (state == PlusInfinity)
        total = kPrF64Infinity;
    else if (state == MinusInfinity)
        total = -kPrF64Infinity;
    else if (state == Finite)
        total = sum.round();
    sum.partials.reset();
    return resultNumber(call, total);
}

// Math.max (ecma262/#sec-math.max) and Math.min (ecma262/#sec-math.min), by the magic: 0 and 1.
bool mathMaxMin(JsCallInfo* call) {
    bool min = call->callee->magic == 1;
    double best = min ? kPrF64Infinity : -kPrF64Infinity;
    bool nan = false;
    for (uint32_t i = 0; i < call->argc; ++i) {
        double x = 0;
        if (!jsToNumber(call->realm, call->args[i], &x))
            return false;
        if (x != x)
            nan = true;
        else if (min && (x < best || (x == 0 && best == 0 && prF64SignBit(x))))
            best = x;
        else if (!min && (x > best || (x == 0 && best == 0 && !prF64SignBit(x))))
            best = x;
    }
    return resultNumber(call, nan ? kPrF64Nan : best);
}

// Math.pow (ecma262/#sec-math.pow).
bool mathPow(JsCallInfo* call) {
    double x = 0;
    double y = 0;
    if (!argNumber(call, 0, &x) || !argNumber(call, 1, &y))
        return false;
    if (y != y || ((x == 1 || x == -1) && !prF64IsFinite(y)))
        return resultNumber(call, kPrF64Nan);
    return resultNumber(call, y == 0 ? 1 : prF64Pow(x, y));
}

// Math.atan2 (ecma262/#sec-math.atan2).
bool mathAtan2(JsCallInfo* call) {
    double y = 0;
    double x = 0;
    return argNumber(call, 0, &y) && argNumber(call, 1, &x) && resultNumber(call, prF64Atan2(y, x));
}

// Math.random (ecma262/#sec-math.random).
bool mathRandom(JsCallInfo* call) {
    return resultNumber(call, prRandomF64(&call->realm->random));
}

// Math.imul (ecma262/#sec-math.imul).
bool mathImul(JsCallInfo* call) {
    int32_t a = 0;
    int32_t b = 0;
    if (!jsToInt32(call->realm, jsArg(call, 0), &a) || !jsToInt32(call->realm, jsArg(call, 1), &b))
        return false;
    return resultNumber(call, int32_t(uint32_t(a) * uint32_t(b)));
}

// Math.hypot (ecma262/#sec-math.hypot). The squares are of each value over the largest magnitude, so that their sum
// neither overflows nor underflows where the result does not, and a compensated sum keeps the bits that adding small
// squares to a large one would lose.
bool mathHypot(JsCallInfo* call) {
    RawArray<double> values;
    bool infinite = false;
    bool nan = false;
    double largest = 0;
    for (uint32_t i = 0; i < call->argc; ++i) {
        double x = 0;
        if (!jsToNumber(call->realm, call->args[i], &x)) {
            values.reset();
            return false;
        }
        infinite = infinite || (!prF64IsFinite(x) && x == x);
        nan = nan || x != x;
        double magnitude = prF64Abs(x);
        largest = magnitude > largest ? magnitude : largest;
        values.push(x);
    }
    double result = 0;
    if (infinite) {
        result = kPrF64Infinity;
    } else if (nan) {
        result = kPrF64Nan;
    } else if (largest != 0) {
        double sum = 0;
        double compensation = 0;
        for (double x : values) {
            double scaled = x / largest;
            double term = scaled * scaled - compensation;
            double next = sum + term;
            compensation = (next - sum) - term;
            sum = next;
        }
        result = largest * prF64Sqrt(sum);
    }
    values.reset();
    return resultNumber(call, result);
}

// ---------------------------------------------------------------------------------------------------------------------
// Errors

// The constructors of the errors, by the magic: the PrJsErrorKind. AggregateError takes its errors first, an iterable
// that it lists. get Error.prototype.stack (tc39/proposal-error-stack-accessor): the stack of an object with
// [[ErrorData]], and undefined for any other object.
bool errorStackGet(JsCallInfo* call) {
    JsObject* object = jsObjectOf(call->receiver);
    if (object == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not an object");
    const JsString* stack = jsObjectStack(call->heap, object);
    return result(call, stack != nullptr ? jsCellValue(stack) : kJsUndefined);
}

// set Error.prototype.stack (tc39/proposal-error-stack-accessor): the value becomes the receiver's own stack property,
// a data property, unless the receiver is %Error.prototype% itself, which keeps the accessor.
bool errorStackSet(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsObject* object = jsObjectOf(call->receiver);
    if (object == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the receiver is not an object");
    if (object == realm->errorPrototypes[0])
        return true;
    JsKey key = jsKeyName(jsNameFromText(call->heap, "stack"));
    JsDescriptor own = {};
    if (!jsGetOwnProperty(realm, object, key, &own))
        return false;
    if (own.fields == 0) {
        bool done = false;
        JsDescriptor value = {
            .fields = JsDescriptorField_Value | JsDescriptorField_Writable | JsDescriptorField_Enumerable |
                JsDescriptorField_Configurable,
            .writable = true,
            .enumerable = true,
            .configurable = true,
            .value = jsArg(call, 0),
        };
        if (!jsDefineOwnProperty(realm, object, key, value, &done))
            return false;
        return done || jsThrow(realm, PrJsErrorKind_TypeError, "cannot define the stack property");
    }
    return jsSet(realm, call->receiver, key, jsArg(call, 0), true);
}

bool errorConstruct(JsCallInfo* call) {
    JsHeap* heap = call->heap;
    JsRealm* realm = call->realm;
    JsObject* proto = nullptr;
    uint32_t kind = call->callee->magic;
    if (!prototypeOf(call, [kind](const JsRealm* r) { return r->errorPrototypes[kind]; }, &proto))
        return false;
    JsObject* error = jsObjectCreate(heap, proto, JsObjectClass_Error);
    bool aggregate = kind == PrJsErrorKind_AggregateError;
    bool suppressed = kind == PrJsErrorKind_SuppressedError;
    uint32_t messageAt = 0;
    if (aggregate)
        messageAt = 1;
    else if (suppressed)
        messageAt = 2;
    if (!jsIsUndefined(jsArg(call, messageAt))) {
        JsString* message = nullptr;
        if (!argString(call, messageAt, &message))
            return false;
        jsDefineOwn(heap, error, jsKeyName(heap->nameMessage), jsCellValue(message), JsPropertyFlag_Hidden);
    }
    // InstallErrorCause (ecma262/#sec-installerrorcause): the options' cause, if they have one. A SuppressedError takes
    // no options.
    JsObject* options = suppressed ? nullptr : jsObjectOf(jsArg(call, messageAt + 1));
    if (options != nullptr) {
        JsKey cause = jsKeyName(jsNameFromText(heap, "cause"));
        bool has = false;
        PrJsValue value = kJsUndefined;
        if (!jsHasProperty(realm, options, cause, &has) || (has && !jsGet(realm, jsCellValue(options), cause, &value)))
            return false;
        if (has)
            jsDefineOwn(heap, error, cause, value, JsPropertyFlag_Hidden);
    }
    // The stack's first line names the error with its message.
    jsErrorCaptureStack(heap, error, nullptr);
    if (aggregate) {
        JsObject* errors = jsArrayCreate(heap, realm, 0);
        JsIteratorRecord record = {};
        if (!jsGetIterator(realm, jsArg(call, 0), &record))
            return false;
        uint32_t mark = heap->scope.count;
        for (;; jsScopeRestore(heap, mark)) {
            PrJsValue item = kJsUndefined;
            bool done = false;
            if (!jsIteratorStep(realm, record, &item, &done))
                return false;
            if (done)
                break;
            jsArrayPush(errors, item);
        }
        jsDefineNamed(realm, error, "errors", jsCellValue(errors), JsPropertyFlag_Hidden);
    }
    // A SuppressedError's error, and the error that it suppresses (ecma262/#sec-suppressederror-constructor).
    if (suppressed) {
        jsDefineNamed(realm, error, "error", jsArg(call, 0), JsPropertyFlag_Hidden);
        jsDefineNamed(realm, error, "suppressed", jsArg(call, 1), JsPropertyFlag_Hidden);
    }
    return result(call, jsCellValue(error));
}

// Error.isError (ecma262/#sec-error.iserror): whether a value is an error object, which a proxy of one is not.
bool errorIsError(JsCallInfo* call) {
    JsObject* object = jsObjectOf(jsArg(call, 0));
    return result(call, jsBool(object != nullptr && jsHasErrorData(call->heap, object)));
}

// Error.prototype.toString (ecma262/#sec-error.prototype.tostring).
bool errorToString(JsCallInfo* call) {
    JsObject* error = jsObjectOf(call->receiver);
    if (error == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "Error.prototype.toString's receiver is not an object");
    PrJsValue name = kJsUndefined;
    PrJsValue message = kJsUndefined;
    JsString* nameString = nullptr;
    JsString* messageString = nullptr;
    if (!jsGet(call->realm, call->receiver, jsKeyName(call->heap->nameName), &name) ||
            !jsGet(call->realm, call->receiver, jsKeyName(call->heap->nameMessage), &message))
        return false;
    if (jsIsUndefined(name))
        nameString = text(call->heap, "Error");
    else if (!jsToString(call->realm, name, &nameString))
        return false;
    if (jsIsUndefined(message))
        messageString = text(call->heap, "");
    else if (!jsToString(call->realm, message, &messageString))
        return false;
    if (nameString->length == 0)
        return result(call, jsCellValue(messageString));
    if (messageString->length == 0)
        return result(call, jsCellValue(nameString));
    JsString* joined = jsStringConcat(call->realm, jsStringAffix(call->heap, "", nameString, ": "), messageString);
    return joined != nullptr && result(call, jsCellValue(joined));
}

// ---------------------------------------------------------------------------------------------------------------------
// Globals

// eval (ecma262/#sec-eval-x), which runs a string as a script of its realm and returns its completion value, as an
// indirect call does. Any other value is its own result.
bool globalEval(JsCallInfo* call) {
    const JsString* source = jsStringOf(jsArg(call, 0));
    if (source == nullptr)
        return result(call, jsArg(call, 0));
    return jsEvaluateFrom(call->realm, jsStringView(source), jsRunningCode(call->heap), &call->result);
}

// isNaN (ecma262/#sec-isnan-number) and isFinite (ecma262/#sec-isfinite-number).
bool globalIsNaN(JsCallInfo* call) {
    double number = 0;
    if (!argNumber(call, 0, &number))
        return false;
    return result(call, jsBool(call->callee->magic == 0 ? number != number : prF64IsFinite(number)));
}

// parseFloat (ecma262/#sec-parsefloat-string).
bool globalParseFloat(JsCallInfo* call) {
    JsString* string = nullptr;
    if (!argString(call, 0, &string))
        return false;
    PrStringView view = jsTrimText(jsStringView(string), true, false);
    const char* buffer = view.data;
    size_t size = view.size;
    bool negative = size != 0 && buffer[0] == '-';
    size_t sign = size != 0 && (buffer[0] == '-' || buffer[0] == '+') ? 1 : 0;
    PrStringView rest = {buffer + sign, size - sign};
    if (rest.size >= 8 && PrStringView{rest.data, 8} == "Infinity")
        return resultNumber(call, negative ? -kPrF64Infinity : kPrF64Infinity);
    // The longest prefix that is a decimal literal.
    size_t end = sign;
    bool digits = false;
    while (end < size && buffer[end] >= '0' && buffer[end] <= '9') {
        ++end;
        digits = true;
    }
    if (end < size && buffer[end] == '.') {
        ++end;
        while (end < size && buffer[end] >= '0' && buffer[end] <= '9') {
            ++end;
            digits = true;
        }
    }
    if (!digits)
        return resultNumber(call, kPrF64Nan);
    if (end < size && (buffer[end] | 0x20) == 'e') {
        size_t mark = end;
        ++end;
        if (end < size && (buffer[end] == '+' || buffer[end] == '-'))
            ++end;
        if (end < size && buffer[end] >= '0' && buffer[end] <= '9') {
            while (end < size && buffer[end] >= '0' && buffer[end] <= '9')
                ++end;
        } else {
            end = mark;
        }
    }
    double value = 0;
    prF64ParsePrefix({view.data, end}, &value);
    return resultNumber(call, value);
}

// A digit's value in the radices up to 36, or 99 for a character that is no digit.
int32_t digitValue(uint8_t c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    uint8_t lower = c | 0x20;
    return lower >= 'a' && lower <= 'z' ? lower - 'a' + 10 : 99;
}

// `value` times 2^`exponent`, which is exact for an integer of at most 53 bits until it overflows to infinity.
double scaleUp(double value, int32_t exponent) {
    for (; exponent >= 64; exponent -= 64)
        value *= 18446744073709551616.0;
    return value * double(uint64_t(1) << exponent);
}

// The value of digits in a radix that is a power of two, rounded once to the nearest double, ties to even, as parseInt
// must for such a radix: the bits past the first 64 only decide the rounding.
double binaryDigitsValue(PrStringView digits, int32_t radix) {
    uint32_t bitsPerDigit = prU64LowestBit(uint64_t(radix));
    uint64_t mantissa = 0;
    uint32_t bits = 0;          // the significant bits in `mantissa`
    int32_t dropped = 0;        // the bits past `mantissa`, which scale it
    bool sticky = false;        // a dropped bit is set
    for (char c : digits) {
        uint32_t digit = uint32_t(digitValue(uint8_t(c)));
        for (uint32_t b = bitsPerDigit; b-- > 0;) {
            uint32_t bit = (digit >> b) & 1;
            if (bits == 0 && bit == 0)
                continue;
            if (bits < 64) {
                mantissa = mantissa << 1 | bit;
                ++bits;
            } else {
                ++dropped;
                sticky = sticky || bit != 0;
            }
        }
    }
    if (bits <= 53)
        return scaleUp(double(mantissa), dropped);
    // Round the 64-or-fewer bits to 53: half of the last kept bit is `half`, and the dropped bits break a tie.
    uint32_t shift = bits - 53;
    uint64_t rest = mantissa & ((uint64_t(1) << shift) - 1);
    uint64_t half = uint64_t(1) << (shift - 1);
    uint64_t kept = mantissa >> shift;
    if (rest > half || (rest == half && (sticky || (kept & 1) != 0)))
        ++kept;
    return scaleUp(double(kept), dropped + int32_t(shift));
}

// parseInt (ecma262/#sec-parseint-string-radix).
bool globalParseInt(JsCallInfo* call) {
    JsString* string = nullptr;
    double radixNumber = 0;
    if (!argString(call, 0, &string) || !argNumber(call, 1, &radixNumber))
        return false;
    int32_t radix = 0;
    jsToInt32(call->realm, jsNumber(radixNumber), &radix);
    PrStringView text = jsTrimText(jsStringView(string), true, false);
    const char* units = text.data;
    size_t at = 0;
    bool negative = false;
    if (at < text.size && (units[at] == '+' || units[at] == '-')) {
        negative = units[at] == '-';
        ++at;
    }
    bool stripPrefix = true;
    if (radix != 0) {
        if (radix < 2 || radix > 36)
            return resultNumber(call, kPrF64Nan);
        stripPrefix = radix == 16;
    } else {
        radix = 10;
    }
    if (stripPrefix && at + 1 < text.size && units[at] == '0' && (units[at + 1] | 0x20) == 'x') {
        at += 2;
        radix = 16;
    }
    size_t first = at;
    while (at < text.size && digitValue(uint8_t(units[at])) < radix)
        ++at;
    if (at == first)
        return resultNumber(call, kPrF64Nan);
    PrStringView digits = {units + first, at - first};
    double value = 0;
    if (radix == 10) {
        prF64ParsePrefix(digits, &value);
    } else if ((radix & (radix - 1)) == 0) {
        value = binaryDigitsValue(digits, radix);
    } else {
        // Another radix's value may be approximated past 2^53: each digit is exact up to there.
        for (char c : digits)
            value = value * radix + digitValue(uint8_t(c));
    }
    return resultNumber(call, negative ? -value : value);
}

// ---------------------------------------------------------------------------------------------------------------------
// The URI handling functions (ecma262/#sec-uri-handling-functions), and Annex B's escape and unescape
//
// A string's text is WTF-8, so the bytes of a code point are those of its UTF-8 encoding, which the encoders escape.

// The ASCII characters besides letters and digits that encodeURIComponent leaves
// (ecma262/#sec-encodeuricomponent-uricomponent), those that encodeURI also leaves (ecma262/#sec-encodeuri-uri) and
// decodeURI keeps escaped, and those that escape leaves (ecma262/#sec-escape-string).
constexpr PrStringView kUriUnreserved = "-_.!~*'()";
constexpr PrStringView kUriReserved = ";/?:@&=+$,#";
constexpr PrStringView kEscapeUnescaped = "@*_+-./";

bool isMark(uint32_t c, PrStringView marks) {
    for (char mark : marks) {
        if (uint32_t(uint8_t(mark)) == c)
            return true;
    }
    return false;
}

// True if `c` is a letter, a digit, or one of `marks`.
bool isUnescaped(char c, PrStringView marks) {
    return prAsciiIsDigit(c) || prAsciiIsLetter(c) || isMark(uint8_t(c), marks);
}

// Appends %XX for 2 `digits`, or %uXXXX for 4.
void appendEscape(JsStringBuilder* out, uint32_t value, uint32_t digits) {
    char text[6] = {'%', 'u'};
    uint32_t at = digits == 4 ? 2 : 1;
    for (uint32_t i = digits; i-- > 0;)
        text[at++] = "0123456789ABCDEF"[(value >> (i * 4)) & 0xf];
    out->appendAscii({text, at});
}

// The value of the two hexadecimal digits at `at`, or -1 if there are not two.
int32_t hexByte(PrStringView text, size_t at) {
    if (at + 2 > text.size || !prAsciiIsHexDigit(text.data[at]) || !prAsciiIsHexDigit(text.data[at + 1]))
        return -1;
    return int32_t(prAsciiHexValue(text.data[at]) * 16 + prAsciiHexValue(text.data[at + 1]));
}

bool isSurrogate(uint32_t codePoint) {
    return codePoint >= 0xd800 && codePoint <= 0xdfff;
}

// Encode (ecma262/#sec-encode): escapes the UTF-8 bytes of each code point, except an ASCII character that it leaves,
// the reserved ones too unless it encodes a `component`. A lone surrogate has no UTF-8, and throws a URIError.
bool uriEncode(JsCallInfo* call, bool component) {
    JsString* string = nullptr;
    if (!argString(call, 0, &string))
        return false;
    PrStringView text = jsStringView(string);
    JsStringBuilder out = {};
    for (size_t at = 0; at < text.size;) {
        uint32_t codePoint = 0;
        uint32_t size = prWtf8Decode(text, at, &codePoint);
        if (isSurrogate(codePoint)) {
            out.reset();
            return jsThrow(call->realm, PrJsErrorKind_URIError, "URI malformed");
        }
        bool leaves = isUnescaped(text.data[at], kUriUnreserved) || (!component && isMark(codePoint, kUriReserved));
        if (size == 1 && leaves) {
            out.appendAscii({text.data + at, 1});
        } else {
            for (uint32_t i = 0; i < size; ++i)
                appendEscape(&out, uint8_t(text.data[at + i]), 2);
        }
        at += size;
    }
    return out.finish(call->realm, &call->result);
}

// Decode (ecma262/#sec-decode): unescapes each escaped UTF-8 sequence, except a reserved character unless it decodes a
// `component`, which stays escaped. An escape that is not a whole sequence of valid UTF-8 throws a URIError.
bool uriDecode(JsCallInfo* call, bool component) {
    JsString* string = nullptr;
    if (!argString(call, 0, &string))
        return false;
    PrStringView text = jsStringView(string);
    JsStringBuilder out = {};
    size_t at = 0;
    while (at < text.size) {
        size_t escape = at;
        while (escape < text.size && text.data[escape] != '%')
            ++escape;
        out.appendText({text.data + at, escape - at});
        if (escape == text.size)
            break;
        int32_t lead = hexByte(text, escape + 1);
        at = escape + 3;
        uint32_t size = lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
        bool valid = lead >= 0 && (lead < 0x80 || (lead >= 0xc0 && lead < 0xf8));
        uint32_t codePoint = size == 1 ? uint32_t(lead) : uint32_t(lead) & (0xffu >> (size + 1));
        for (uint32_t i = 1; valid && i < size; ++i) {
            int32_t next = at < text.size && text.data[at] == '%' ? hexByte(text, at + 1) : -1;
            valid = next >= 0 && (next & 0xc0) == 0x80;
            codePoint = codePoint << 6 | (uint32_t(next) & 0x3f);
            at += 3;
        }
        constexpr uint32_t kSmallest[] = {0, 0, 0x80, 0x800, 0x10000};
        if (!valid || codePoint < kSmallest[size] || codePoint > kPrUtf8MaxCodePoint || isSurrogate(codePoint)) {
            out.reset();
            return jsThrow(call->realm, PrJsErrorKind_URIError, "URI malformed");
        }
        if (!component && isMark(codePoint, kUriReserved))
            out.appendAscii({text.data + escape, 3});
        else
            out.appendCodePoint(codePoint);
    }
    return out.finish(call->realm, &call->result);
}

// encodeURI (ecma262/#sec-encodeuri-uri) and encodeURIComponent (ecma262/#sec-encodeuricomponent-uricomponent), by the
// magic: 0 and 1.
bool globalEncodeUri(JsCallInfo* call) {
    return uriEncode(call, call->callee->magic == 1);
}

// decodeURI (ecma262/#sec-decodeuri-encodeduri) and decodeURIComponent
// (ecma262/#sec-decodeuricomponent-encodeduricomponent), by the magic: 0 and 1.
bool globalDecodeUri(JsCallInfo* call) {
    return uriDecode(call, call->callee->magic == 1);
}

// escape (ecma262/#sec-escape-string): each UTF-16 code unit as %XX below 256 or else %uXXXX, except an ASCII character
// that it leaves.
bool globalEscape(JsCallInfo* call) {
    JsString* string = nullptr;
    if (!argString(call, 0, &string))
        return false;
    PrStringView text = jsStringView(string);
    JsStringBuilder out = {};
    for (size_t at = 0; at < text.size;) {
        uint32_t codePoint = 0;
        uint32_t size = prWtf8Decode(text, at, &codePoint);
        if (size == 1 && isUnescaped(text.data[at], kEscapeUnescaped)) {
            out.appendAscii({text.data + at, 1});
        } else if (codePoint < 0x100) {
            appendEscape(&out, codePoint, 2);
        } else if (codePoint < 0x10000) {
            appendEscape(&out, codePoint, 4);
        } else {
            appendEscape(&out, 0xd800 + ((codePoint - 0x10000) >> 10), 4);
            appendEscape(&out, 0xdc00 + ((codePoint - 0x10000) & 0x3ff), 4);
        }
        at += size;
    }
    return out.finish(call->realm, &call->result);
}

// unescape (ecma262/#sec-unescape-string): each %uXXXX and %XX as its code unit.
bool globalUnescape(JsCallInfo* call) {
    JsString* string = nullptr;
    if (!argString(call, 0, &string))
        return false;
    PrStringView text = jsStringView(string);
    JsStringBuilder out = {};
    size_t at = 0;
    while (at < text.size) {
        size_t escape = at;
        while (escape < text.size && text.data[escape] != '%')
            ++escape;
        out.appendText({text.data + at, escape - at});
        if (escape == text.size)
            break;
        bool wide = escape + 1 < text.size && text.data[escape + 1] == 'u';
        int32_t high = wide ? hexByte(text, escape + 2) : -1;
        int32_t low = high >= 0 ? hexByte(text, escape + 4) : -1;
        int32_t byte = hexByte(text, escape + 1);
        if (low >= 0) {
            out.appendUnit(uint16_t(high << 8 | low));
            at = escape + 6;
        } else if (byte >= 0) {
            out.appendUnit(uint16_t(byte));
            at = escape + 3;
        } else {
            out.appendAscii("%");
            at = escape + 1;
        }
    }
    return out.finish(call->realm, &call->result);
}

// Defines Symbol.species (ecma262/#sec-symbol.species) on a constructor, as a getter of the receiver.
void speciesAccessor(JsRealm* realm, JsObject* constructor) {
    JsHeap* heap = realm->heap;
    JsAccessor* accessor = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
    accessor->getter = jsCellValue(jsNativeCreate(realm, "get [Symbol.species]", 0, speciesGetter));
    jsDefineOwn(heap, constructor, jsWellKnownKey(heap, JsWellKnown_Species), jsCellValue(accessor),
        JsPropertyFlag_Configurable | JsPropertyFlag_Accessor);
}

void defineMath(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    JsObject* math = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    jsDefineNamed(realm, realm->global, "Math", jsCellValue(math), JsPropertyFlag_Hidden);
    // Math[%Symbol.toStringTag%] (ecma262/#sec-math-%symbol.tostringtag%).
    jsDefineOwn(heap, math, jsWellKnownKey(heap, JsWellKnown_ToStringTag), jsCellValue(jsStringFromText(heap, "Math")),
        JsPropertyFlag_Configurable);
    struct Unary {
        PrStringView name;
        uint32_t magic;
    };
    const Unary unaries[] = {
        {"abs", MathUnary_Abs},
        {"acos", MathUnary_Acos},
        {"asin", MathUnary_Asin},
        {"atan", MathUnary_Atan},
        {"ceil", MathUnary_Ceil},
        {"cos", MathUnary_Cos},
        {"exp", MathUnary_Exp},
        {"floor", MathUnary_Floor},
        {"log", MathUnary_Log},
        {"round", MathUnary_Round},
        {"sin", MathUnary_Sin},
        {"sqrt", MathUnary_Sqrt},
        {"tan", MathUnary_Tan},
        {"trunc", MathUnary_Trunc},
        {"sign", MathUnary_Sign},
        {"log2", MathUnary_Log2},
        {"log10", MathUnary_Log10},
        {"cbrt", MathUnary_Cbrt},
        {"fround", MathUnary_Fround},
        {"f16round", MathUnary_F16round},
        {"log1p", MathUnary_Log1p},
        {"expm1", MathUnary_Expm1},
        {"sinh", MathUnary_Sinh},
        {"cosh", MathUnary_Cosh},
        {"tanh", MathUnary_Tanh},
        {"asinh", MathUnary_Asinh},
        {"acosh", MathUnary_Acosh},
        {"atanh", MathUnary_Atanh},
        {"clz32", MathUnary_Clz32},
    };
    for (const Unary& unary : unaries)
        method(realm, math, unary.name, 1, mathUnary, unary.magic);
    method(realm, math, "max", 2, mathMaxMin, 0);
    method(realm, math, "min", 2, mathMaxMin, 1);
    method(realm, math, "pow", 2, mathPow);
    method(realm, math, "atan2", 2, mathAtan2);
    method(realm, math, "random", 0, mathRandom);
    method(realm, math, "imul", 2, mathImul);
    method(realm, math, "hypot", 2, mathHypot);
    method(realm, math, "sumPrecise", 1, mathSumPrecise);
    struct Constant {
        PrStringView name;
        double value;
    };
    const Constant constants[] = {
        {"PI", 3.141592653589793}, {"E", 2.718281828459045}, {"LN2", 0.6931471805599453},
        {"LN10", 2.302585092994046}, {"LOG2E", 1.4426950408889634}, {"LOG10E", 0.4342944819032518},
        {"SQRT2", 1.4142135623730951}, {"SQRT1_2", 0.7071067811865476},
    };
    for (const Constant& constant : constants)
        jsDefineNamed(realm, math, constant.name, jsNumber(constant.value), 0);
}

// Parses and compiles an eval's code (PerformEval, ecma262/#sec-performeval): an indirect eval's without `context`, or
// the code of `caller`'s direct eval `site`, and runs it in `environment` with `receiver`. Its name and its imports are
// its caller's, or eval's own without a caller.
bool evaluateEval(JsRealm* realm, PrStringView source, const JsCode* PR_NULLABLE caller, const JsParseEval* PR_NULLABLE context,
        uint32_t site, JsEnvironment* PR_NULLABLE environment, PrJsValue receiver, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    JsString* name = caller != nullptr ? caller->source : nullptr;
    if (name == nullptr)
        name = jsStringFromText(heap, "eval");
    JsTree tree = {};
    JsSourceError error = {};
    bool ok = false;
    if (context != nullptr)
        ok = jsParseEval(heap, source, context, &tree, &error);
    else
        ok = jsParse(heap, source, 1, nullptr, &tree, &error);
    JsCode* code = nullptr;
    if (ok)
        code = jsCompileEval(realm, &tree, name, context != nullptr ? caller : nullptr, site, &error);
    jsTreeReset(&tree);
    if (code == nullptr)
        return jsThrowSourceError(realm, &error, name);
    jsSourceErrorReset(&error);
    if (caller != nullptr && caller->module != nullptr)
        jsModuleAdopt(code, caller->module);
    return jsRunEval(realm, code, environment, receiver, out);
}

} // namespace

void jsRealmInit(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    realm->random = {.state = prRandomSeed()};
    realm->objectPrototype = jsObjectCreate(heap, nullptr, JsObjectClass_Plain);
    realm->objectPrototype->immutablePrototype = true;
    realm->functionPrototype = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Native);
    jsAs<JsNativeObject>(realm->functionPrototype)->native = functionPrototypeCall;
    jsAs<JsNativeObject>(realm->functionPrototype)->realm = realm;
    realm->arrayPrototype = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Array);
    realm->stringPrototype = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_String);
    jsAs<JsInternalObject>(realm->stringPrototype)->primitive = jsCellValue(text(heap, ""));
    // String.prototype is a String object of the empty string (ecma262/#sec-properties-of-the-string-prototype-object),
    // whose length is 0.
    jsDefineOwn(heap, realm->stringPrototype, jsKeyName(heap->nameLength), jsNumber(0), 0);
    realm->numberPrototype = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Number);
    jsAs<JsInternalObject>(realm->numberPrototype)->primitive = jsNumber(0);
    realm->booleanPrototype = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Boolean);
    jsAs<JsInternalObject>(realm->booleanPrototype)->primitive = jsBool(false);
    // A host may make the global object its window's wrapper (prJsRealmSetGlobalHandle), so it has a wrapper's cell.
    realm->global = jsObjectCreateLaidOut(heap, realm->objectPrototype, JsObjectClass_Plain, JsObjectClass_Wrapper);
    realm->lexicals = jsObjectCreate(heap, nullptr, JsObjectClass_Plain);
    // Global reads cache where they find their bindings, so a change to either object's properties invalidates them.
    realm->global->cacheWatched = true;
    realm->lexicals->cacheWatched = true;
    realm->classConstructors = jsObjectCreate(heap, nullptr, JsObjectClass_Plain);
    realm->classPrototypes = jsObjectCreate(heap, nullptr, JsObjectClass_Plain);
    realm->classUnscopables = jsObjectCreate(heap, nullptr, JsObjectClass_Plain);
    jsSymbolInit(realm);
    jsBigIntInit(realm);
    jsDefineNamed(realm, realm->global, "globalThis", jsCellValue(realm->global), JsPropertyFlag_Hidden);
    jsDefineNamed(realm, realm->global, "NaN", jsNumber(kPrF64Nan), 0);
    jsDefineNamed(realm, realm->global, "Infinity", jsNumber(kPrF64Infinity), 0);
    jsDefineNamed(realm, realm->global, "undefined", kJsUndefined, 0);

    // Object
    JsObject* object = constructor(realm, "Object", 1, objectConstruct, realm->objectPrototype);
    JsObject* op = realm->objectPrototype;
    method(realm, op, "hasOwnProperty", 1, objectHasOwnProperty);
    method(realm, op, "isPrototypeOf", 1, objectIsPrototypeOf);
    method(realm, op, "propertyIsEnumerable", 1, objectPropertyIsEnumerable);
    method(realm, op, "toString", 0, objectToString);
    method(realm, op, "toLocaleString", 0, objectToLocaleString);
    method(realm, op, "valueOf", 0, objectValueOf);
    JsAccessor* protoAccessor = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
    protoAccessor->getter = jsCellValue(jsNativeCreate(realm, "get __proto__", 0, objectProtoGetter));
    protoAccessor->setter = jsCellValue(jsNativeCreate(realm, "set __proto__", 1, objectProtoSetter));
    jsDefineNamed(realm, op, "__proto__", jsCellValue(protoAccessor),
        JsPropertyFlag_Configurable | JsPropertyFlag_Accessor);
    method(realm, op, "__defineGetter__", 2, objectDefineAccessor, 0);
    method(realm, op, "__defineSetter__", 2, objectDefineAccessor, 1);
    method(realm, op, "__lookupGetter__", 1, objectLookupAccessor, 0);
    method(realm, op, "__lookupSetter__", 1, objectLookupAccessor, 1);
    method(realm, object, "keys", 1, objectKeys, 0);
    method(realm, object, "values", 1, objectKeys, 1);
    method(realm, object, "entries", 1, objectKeys, 2);
    method(realm, object, "getOwnPropertyNames", 1, objectGetOwnPropertyNames, 0);
    method(realm, object, "getOwnPropertySymbols", 1, objectGetOwnPropertyNames, 1);
    method(realm, object, "getPrototypeOf", 1, objectGetPrototypeOf);
    method(realm, object, "is", 2, objectIs);
    method(realm, object, "setPrototypeOf", 2, objectSetPrototypeOf);
    method(realm, object, "defineProperty", 3, objectDefineProperty);
    method(realm, object, "defineProperties", 2, objectDefineProperties);
    method(realm, object, "create", 2, objectCreate);
    method(realm, object, "getOwnPropertyDescriptor", 2, objectGetOwnPropertyDescriptor);
    method(realm, object, "getOwnPropertyDescriptors", 1, objectGetOwnPropertyDescriptors);
    method(realm, object, "hasOwn", 2, objectHasOwn);
    method(realm, object, "preventExtensions", 1, objectFreeze, 0);
    method(realm, object, "seal", 1, objectFreeze, 1);
    method(realm, object, "freeze", 1, objectFreeze, 2);
    method(realm, object, "isExtensible", 1, objectIsFrozen, 0);
    method(realm, object, "isSealed", 1, objectIsFrozen, 1);
    method(realm, object, "isFrozen", 1, objectIsFrozen, 2);
    method(realm, object, "assign", 2, objectAssign);
    method(realm, object, "fromEntries", 1, objectFromEntries);
    method(realm, object, "groupBy", 2, objectGroupBy);

    // Function
    JsObject* fp = realm->functionPrototype;
    jsDefineOwn(heap, fp, jsKeyName(heap->nameLength), jsNumber(0), JsPropertyFlag_Configurable);
    jsDefineOwn(heap, fp, jsKeyName(heap->nameName), jsCellValue(text(heap, "")), JsPropertyFlag_Configurable);
    JsObject* functionConstructor = constructor(realm, "Function", 1, functionConstruct, fp);
    // %ThrowTypeError%, a frozen function without a name, and Function.prototype's caller and arguments
    // (ecma262/#sec-addrestrictedfunctionproperties), which it is.
    JsNativeObject* thrower = jsNativeCreate(realm, "", 0, throwTypeError);
    jsDefineOwn(heap, thrower, jsKeyName(heap->nameLength), jsNumber(0), 0);
    jsDefineOwn(heap, thrower, jsKeyName(heap->nameName), *jsFindOwn(heap, thrower, jsKeyName(heap->nameName)).value, 0);
    thrower->extensible = false;
    realm->throwTypeError = thrower;
    jsFunctionLegacyInit(realm);
    const PrStringView restrictedNames[] = {"caller", "arguments"};
    for (PrStringView restricted : restrictedNames) {
        JsAccessor* accessor = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
        accessor->getter = jsCellValue(thrower);
        accessor->setter = jsCellValue(thrower);
        jsDefineNamed(realm, fp, restricted, jsCellValue(accessor),
            JsPropertyFlag_Configurable | JsPropertyFlag_Accessor);
    }
    method(realm, fp, "call", 1, functionCall);
    method(realm, fp, "apply", 2, functionApply);
    method(realm, fp, "bind", 1, functionBind);
    method(realm, fp, "toString", 0, functionToString);
    jsDefineOwn(heap, fp, jsWellKnownKey(heap, JsWellKnown_HasInstance),
        jsCellValue(jsNativeCreate(realm, "[Symbol.hasInstance]", 1, functionHasInstance)), 0);

    // Array
    JsObject* array = constructor(realm, "Array", 1, arrayConstruct, realm->arrayPrototype);
    realm->arrayConstructor = array;
    method(realm, array, "isArray", 1, arrayIsArray);
    method(realm, array, "from", 1, arrayFrom);
    jsArrayAsyncInit(realm, array);
    method(realm, array, "of", 0, arrayOf);
    speciesAccessor(realm, array);
    JsObject* ap = realm->arrayPrototype;
    method(realm, ap, "push", 1, arrayPush);
    method(realm, ap, "pop", 0, arrayPop);
    method(realm, ap, "shift", 0, arrayShift);
    method(realm, ap, "unshift", 1, arrayUnshift);
    method(realm, ap, "slice", 2, arraySlice);
    method(realm, ap, "splice", 2, arraySplice);
    method(realm, ap, "concat", 1, arrayConcat);
    method(realm, ap, "join", 1, arrayJoin);
    method(realm, ap, "toString", 0, arrayToString);
    method(realm, ap, "indexOf", 1, arrayIndexOf, 0);
    method(realm, ap, "lastIndexOf", 1, arrayIndexOf, 1);
    method(realm, ap, "includes", 1, arrayIndexOf, 2);
    method(realm, ap, "forEach", 1, arrayIterate, Iterate_ForEach);
    method(realm, ap, "map", 1, arrayIterate, Iterate_Map);
    method(realm, ap, "filter", 1, arrayIterate, Iterate_Filter);
    method(realm, ap, "some", 1, arrayIterate, Iterate_Some);
    method(realm, ap, "every", 1, arrayIterate, Iterate_Every);
    method(realm, ap, "find", 1, arrayIterate, Iterate_Find);
    method(realm, ap, "findIndex", 1, arrayIterate, Iterate_FindIndex);
    method(realm, ap, "reduce", 1, arrayReduce, 0);
    method(realm, ap, "reduceRight", 1, arrayReduce, 1);
    method(realm, ap, "reverse", 0, arrayReverse);
    method(realm, ap, "fill", 1, arrayFill);
    method(realm, ap, "sort", 1, arraySort);
    method(realm, ap, "at", 1, arrayAt);
    method(realm, ap, "copyWithin", 2, arrayCopyWithin);
    method(realm, ap, "findLast", 1, arrayFindLast, 0);
    method(realm, ap, "findLastIndex", 1, arrayFindLast, 1);
    method(realm, ap, "flat", 0, arrayFlat);
    method(realm, ap, "flatMap", 1, arrayFlatMap);
    method(realm, ap, "toLocaleString", 0, arrayToLocaleString);
    method(realm, ap, "toReversed", 0, arrayToReversed);
    method(realm, ap, "toSorted", 1, arrayToSorted);
    method(realm, ap, "toSpliced", 2, arrayToSpliced);
    method(realm, ap, "with", 2, arrayWith);
    // The methods that a with of an array leaves to the scope outside it, which code before them may name.
    JsObject* unscopables = jsObjectCreate(heap, nullptr, JsObjectClass_Plain);
    const PrStringView unscopableNames[] = {
        "at", "copyWithin", "entries", "fill", "find", "findIndex", "findLast", "findLastIndex", "flat", "flatMap",
        "includes", "keys", "toReversed", "toSorted", "toSpliced", "values",
    };
    for (PrStringView name : unscopableNames)
        jsDefineNamed(realm, unscopables, name, jsBool(true), JsPropertyFlag_Default);
    jsDefineOwn(heap, ap, jsWellKnownKey(heap, JsWellKnown_Unscopables), jsCellValue(unscopables),
        JsPropertyFlag_Configurable);

    // String
    JsObject* string = constructor(realm, "String", 1, stringConstruct, realm->stringPrototype);
    method(realm, string, "fromCharCode", 1, stringFromCharCode);
    method(realm, string, "fromCodePoint", 1, stringFromCodePoint);
    method(realm, string, "raw", 1, stringRaw);
    JsObject* sp = realm->stringPrototype;
    method(realm, sp, "toString", 0, stringValueOf);
    method(realm, sp, "valueOf", 0, stringValueOf);
    method(realm, sp, "charAt", 1, stringCharAt, 0);
    method(realm, sp, "charCodeAt", 1, stringCharAt, 1);
    method(realm, sp, "codePointAt", 1, stringCharAt, 2);
    method(realm, sp, "at", 1, stringAt);
    method(realm, sp, "isWellFormed", 0, stringIsWellFormed);
    method(realm, sp, "toWellFormed", 0, stringToWellFormed);
    method(realm, sp, "localeCompare", 1, stringLocaleCompare);
    method(realm, sp, "indexOf", 1, stringIndexOf, 0);
    method(realm, sp, "lastIndexOf", 1, stringIndexOf, 1);
    method(realm, sp, "includes", 1, stringIndexOf, 2);
    method(realm, sp, "startsWith", 1, stringIndexOf, 3);
    method(realm, sp, "endsWith", 1, stringIndexOf, 4);
    method(realm, sp, "slice", 2, stringSlice, 0);
    method(realm, sp, "substring", 2, stringSlice, 1);
    method(realm, sp, "substr", 2, stringSlice, 2);
    method(realm, sp, "toLowerCase", 0, stringCase, 0);
    method(realm, sp, "toUpperCase", 0, stringCase, 1);
    method(realm, sp, "toLocaleLowerCase", 0, stringCase, 0);
    method(realm, sp, "toLocaleUpperCase", 0, stringCase, 1);
    method(realm, sp, "trim", 0, stringTrim, 0);
    // trimLeft and trimRight are the same functions as trimStart and trimEnd, as Annex B names them
    // (ecma262/#sec-additional-properties-of-the-string.prototype-object).
    JsObject* trimStart = method(realm, sp, "trimStart", 0, stringTrim, 1);
    JsObject* trimEnd = method(realm, sp, "trimEnd", 0, stringTrim, 2);
    jsDefineNamed(realm, sp, "trimLeft", jsCellValue(trimStart), JsPropertyFlag_Hidden);
    jsDefineNamed(realm, sp, "trimRight", jsCellValue(trimEnd), JsPropertyFlag_Hidden);
    for (uint32_t i = 0; i < countOf(kHtmlMethods); ++i)
        method(realm, sp, kHtmlMethods[i].name, kHtmlMethods[i].attribute.size != 0 ? 1 : 0, stringHtml, i);
    method(realm, sp, "concat", 1, stringConcat);
    method(realm, sp, "repeat", 1, stringRepeat);
    method(realm, sp, "padStart", 1, stringPad, 0);
    method(realm, sp, "padEnd", 1, stringPad, 1);
    method(realm, sp, "normalize", 0, stringNormalize);

    // Number and Boolean
    JsObject* number = constructor(realm, "Number", 1, numberConstruct, realm->numberPrototype);
    JsObject* np = realm->numberPrototype;
    method(realm, np, "valueOf", 0, numberValueOf);
    method(realm, np, "toString", 1, numberToString);
    method(realm, np, "toLocaleString", 0, numberToString);
    method(realm, np, "toFixed", 1, numberToFixed);
    method(realm, np, "toExponential", 1, numberToExponential);
    method(realm, np, "toPrecision", 1, numberToPrecision);
    method(realm, number, "isNaN", 1, numberIs, 0);
    method(realm, number, "isFinite", 1, numberIs, 1);
    method(realm, number, "isInteger", 1, numberIs, 2);
    method(realm, number, "isSafeInteger", 1, numberIs, 3);
    jsDefineNamed(realm, number, "MAX_VALUE", jsNumber(1.7976931348623157e308), 0);
    jsDefineNamed(realm, number, "MIN_VALUE", jsNumber(5e-324), 0);
    jsDefineNamed(realm, number, "MAX_SAFE_INTEGER", jsNumber(9007199254740991.0), 0);
    jsDefineNamed(realm, number, "MIN_SAFE_INTEGER", jsNumber(-9007199254740991.0), 0);
    jsDefineNamed(realm, number, "EPSILON", jsNumber(2.220446049250313e-16), 0);
    jsDefineNamed(realm, number, "POSITIVE_INFINITY", jsNumber(kPrF64Infinity), 0);
    jsDefineNamed(realm, number, "NEGATIVE_INFINITY", jsNumber(-kPrF64Infinity), 0);
    jsDefineNamed(realm, number, "NaN", jsNumber(kPrF64Nan), 0);
    constructor(realm, "Boolean", 1, booleanConstruct, realm->booleanPrototype);
    method(realm, realm->booleanPrototype, "valueOf", 0, booleanValueOf);
    method(realm, realm->booleanPrototype, "toString", 0, booleanToString);

    // Errors
    const PrStringView errorNames[kJsErrorCount] = {
        "Error", "TypeError", "RangeError", "ReferenceError", "SyntaxError", "EvalError", "URIError", "AggregateError",
        "SuppressedError",
    };
    JsObject* errorConstructor = nullptr;
    for (uint32_t i = 0; i < kJsErrorCount; ++i) {
        JsObject* proto = jsObjectCreate(heap, i == 0 ? realm->objectPrototype : realm->errorPrototypes[0],
            JsObjectClass_Plain);
        realm->errorPrototypes[i] = proto;
        uint32_t length = 1;
        if (i == PrJsErrorKind_AggregateError)
            length = 2;
        else if (i == PrJsErrorKind_SuppressedError)
            length = 3;
        JsObject* function = constructor(realm, errorNames[i], length, errorConstruct, proto, i);
        if (i == 0)
            errorConstructor = function;
        else
            jsObjectSetProto(realm->heap, function, errorConstructor);
        jsDefineOwn(heap, proto, jsKeyName(heap->nameName), jsCellValue(text(heap, errorNames[i])),
            JsPropertyFlag_Hidden);
        jsDefineOwn(heap, proto, jsKeyName(heap->nameMessage), jsCellValue(text(heap, "")), JsPropertyFlag_Hidden);
    }
    method(realm, realm->errorPrototypes[0], "toString", 0, errorToString);
    method(realm, errorConstructor, "isError", 1, errorIsError);
    JsAccessor* stack = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
    stack->getter = jsCellValue(jsNativeCreate(realm, "get stack", 0, errorStackGet));
    stack->setter = jsCellValue(jsNativeCreate(realm, "set stack", 1, errorStackSet));
    jsDefineNamed(realm, realm->errorPrototypes[0], "stack", jsCellValue(stack),
        JsPropertyFlag_Configurable | JsPropertyFlag_Accessor);

    // Globals
    realm->evalFunction = method(realm, realm->global, "eval", 1, globalEval);
    method(realm, realm->global, "isNaN", 1, globalIsNaN, 0);
    method(realm, realm->global, "isFinite", 1, globalIsNaN, 1);
    // Number.parseFloat and Number.parseInt are the global functions themselves (ecma262/#sec-number.parsefloat,
    // ecma262/#sec-number.parseint).
    JsObject* parseFloat = method(realm, realm->global, "parseFloat", 1, globalParseFloat);
    JsObject* parseInt = method(realm, realm->global, "parseInt", 2, globalParseInt);
    jsDefineNamed(realm, number, "parseFloat", jsCellValue(parseFloat), JsPropertyFlag_Hidden);
    jsDefineNamed(realm, number, "parseInt", jsCellValue(parseInt), JsPropertyFlag_Hidden);
    method(realm, realm->global, "decodeURI", 1, globalDecodeUri, 0);
    method(realm, realm->global, "decodeURIComponent", 1, globalDecodeUri, 1);
    method(realm, realm->global, "encodeURI", 1, globalEncodeUri, 0);
    method(realm, realm->global, "encodeURIComponent", 1, globalEncodeUri, 1);
    method(realm, realm->global, "escape", 1, globalEscape);
    method(realm, realm->global, "unescape", 1, globalUnescape);
    defineMath(realm);
    jsJsonInit(realm);
    jsIteratorInit(realm);
    jsIteratorHelpersInit(realm);
    jsRegExpInit(realm);
    jsGeneratorInit(realm, functionConstructor);
    jsCollectionInit(realm);
    jsTypedArrayInit(realm);
    jsAtomicsInit(realm);
    jsBase64Init(realm);
    jsWeakRefInit(realm);
    jsPromiseInit(realm);
    jsDisposeInit(realm);
    jsProxyInit(realm);
    jsDateInit(realm);
}

// Runs `source` as a script named `name` from its first line, whose code imports as `module`'s does, or as the script's
// own.
bool evaluateNamed(JsRealm* realm, PrStringView source, JsString* name, uint32_t firstLine, JsObject* PR_NULLABLE module,
    PrJsValue* out);

bool jsEvaluate(JsRealm* realm, PrStringView source, PrStringView name, uint32_t firstLine, PrJsValue* out) {
    return evaluateNamed(realm, source, jsStringFromText(realm->heap, name), firstLine, nullptr, out);
}

bool jsFunctionCreate(JsRealm* realm, PrStringView parameters, PrStringView body, const PrJsValue* PR_NULLABLE scopes,
        uint32_t scopeCount, PrStringView name, uint32_t firstLine, PrJsValue* out) {
    // The parameters and the body parse apart, as CreateDynamicFunction parses them, so that neither reaches past its
    // own text.
    PrRawString text = prRawStringCopy("function anonymous(");
    uint32_t parametersAt = uint32_t(prRawStringView(&text).size);
    prRawStringAppend(&text, parameters);
    prRawStringAppend(&text, "\n) {\n");
    uint32_t bodyAt = uint32_t(prRawStringView(&text).size);
    prRawStringAppend(&text, body);
    prRawStringAppend(&text, "\n}");
    JsParseFunction function = {
        .parameters = parameters,
        .generator = false,
        .async = false,
        .text = prRawStringView(&text),
        .parametersAt = parametersAt,
        .bodyAt = bodyAt,
    };
    JsTree tree = {};
    JsSourceError error = {};
    bool ok = jsParse(realm->heap, body, firstLine, &function, &tree, &error);
    jsTreeReset(&tree);
    prRawStringReset(&text);
    if (!ok) {
        jsThrow(realm, error.kind, prRawStringView(&error.message));
        jsSourceErrorReset(&error);
        return false;
    }
    jsSourceErrorReset(&error);
    // The function closes over the scope objects, the first outermost, as the with statements around it make their
    // object environments. The parameters end at a line break, as they do in the parse above, so that a comment in them
    // ends there, and the wrapper starts as many lines before `firstLine` as the parameters take, so that the body's
    // lines keep their numbers. The numbers wrap below the first line for the parameters alone.
    uint32_t parameterLines = 1;
    for (char c : parameters)
        parameterLines += c == '\n' ? 1 : 0;
    PrRawString wrapper = prRawStringCopy("(function() { ");
    for (uint32_t i = 0; i < scopeCount; ++i) {
        char digits[kPrU64TextMaxBytes];
        prRawStringAppend(&wrapper, "with (this[");
        prRawStringAppend(&wrapper, {digits, prU64FormatDecimal(i, digits)});
        prRawStringAppend(&wrapper, "]) ");
    }
    prRawStringAppend(&wrapper, "return function(");
    prRawStringAppend(&wrapper, parameters);
    prRawStringAppend(&wrapper, "\n) {");
    prRawStringAppend(&wrapper, body);
    prRawStringAppend(&wrapper, "\n}; })");
    PrJsValue outer = kJsUndefined;
    ok = jsEvaluate(realm, prRawStringView(&wrapper), name, firstLine - parameterLines, &outer);
    prRawStringReset(&wrapper);
    if (!ok)
        return false;
    JsArrayObject* list = jsArrayCreate(realm->heap, realm, 0);
    for (uint32_t i = 0; i < scopeCount; ++i)
        jsArrayPush(list, scopes[i]);
    return jsCall(realm, outer, jsCellValue(list), nullptr, 0, out);
}

bool jsEvaluateFrom(JsRealm* realm, PrStringView source, const JsCode* PR_NULLABLE caller, PrJsValue* out) {
    return evaluateEval(realm, source, caller, nullptr, kJsNone, nullptr, jsCellValue(realm->globalThisValue()), out);
}

bool jsDirectEval(JsRealm* realm, const JsCode* caller, uint32_t site, JsEnvironment* PR_NULLABLE environment,
        PrJsValue receiver, PrStringView source, PrJsValue* out) {
    // The innermost function around the call that is no arrow lets the code reach what its own code reaches.
    const JsEvalSite& record = caller->evalSites.data[site];
    JsParseEval context = {.strict = record.strict, .newTarget = record.newTarget};
    bool function = false;
    RawArray<uint32_t> privateNames{};
    for (uint32_t i = 0; i < record.scopeCount; ++i) {
        const JsEvalScope& scope = caller->evalScopes.data[record.firstScope + i];
        if (!function && scope.kind == JsEvalScopeKind_Function && !scope.arrow) {
            context.superProperty = scope.method;
            context.superCall = scope.derived;
            context.fieldInitializer = scope.field;
            function = true;
        }
        // A class's scope holds its private names, which a name's # begins.
        for (uint32_t b = 0; b < scope.bindingCount; ++b) {
            uint32_t name = caller->evalBindings.data[scope.firstBinding + b].name;
            PrStringView text = jsStringView(jsNameString(realm->heap, name));
            if (text.size > 1 && text.data[0] == '#')
                privateNames.push(name);
        }
    }
    context.privateNames = privateNames.data;
    context.privateNameCount = privateNames.count;
    bool ok = evaluateEval(realm, source, caller, &context, site, environment, receiver, out);
    privateNames.reset();
    return ok;
}

bool evaluateNamed(JsRealm* realm, PrStringView source, JsString* name, uint32_t firstLine, JsObject* PR_NULLABLE module,
        PrJsValue* out) {
    JsHeap* heap = realm->heap;
    JsTree tree = {};
    JsSourceError error = {};
    bool ok = jsParse(heap, source, firstLine, nullptr, &tree, &error);
    JsCode* code = ok ? jsCompile(realm, &tree, name, &error) : nullptr;
    jsTreeReset(&tree);
    if (code == nullptr)
        return jsThrowSourceError(realm, &error, name);
    jsSourceErrorReset(&error);
    // The code imports as the module that it runs for does.
    if (module != nullptr)
        jsModuleAdopt(code, module);
    return jsRunScript(realm, code, out);
}

void jsDefineSpecies(JsRealm* realm, JsObject* constructor) {
    speciesAccessor(realm, constructor);
}

bool jsLengthOfArrayLike(JsRealm* realm, JsObject* object, uint64_t* out) {
    if (object->objectClass == JsObjectClass_Array) {
        *out = jsAs<JsArrayObject>(object)->length;
        return true;
    }
    PrJsValue value = kJsUndefined;
    double number = 0;
    if (!jsGet(realm, jsCellValue(object), jsKeyName(realm->heap->nameLength), &value) || !jsToNumber(realm, value, &number))
        return false;
    number = jsToIntegerOrInfinity(number);
    *out = number <= 0 ? 0 : number >= double(kMaxLength) ? kMaxLength : uint64_t(number);
    return true;
}

} // namespace pr_impl
