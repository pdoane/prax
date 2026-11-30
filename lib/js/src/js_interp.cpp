// The interpreter, and the operations of the language that it and the builtins share.
//
// ecma262 - https://tc39.es/ecma262/

#include "js/src/js_interp.h"

#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/float_convert.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/search.h"

#include "js/src/js_api.h"
#include "js/src/js_bigint.h"
#include "js/src/js_builtins.h"
#include "js/src/js_class.h"
#include "js/src/js_compiler.h"
#include "js/src/js_dispose.h"
#include "js/src/js_generator.h"
#include "js/src/js_iterator.h"
#include "js/src/js_module.h"
#include "js/src/js_parser.h"
#include "js/src/js_promise.h"
#include "js/src/js_proxy.h"
#include "js/src/js_regexp.h"
#include "js/src/js_symbol.h"
#include "js/src/js_typed_array.h"

namespace pr_impl {

namespace {

// Returns true if the key is an index of a host collection, whose class has indexed properties
// (PrJsHostClass::indexFn).
bool hostIndexes(const JsObject* object, JsKey key) {
    const PrJsHostClass* hostClass = jsHostClassOf(object);
    return key.isIndex && hostClass != nullptr && hostClass->indexFn != nullptr;
}

// A host collection's indexed property, which its class reads. Returns false if it has none.
bool hostIndexed(JsRealm* realm, const JsObject* object, JsKey key, PrJsValue* out) {
    if (!hostIndexes(object, key))
        return false;
    const JsWrapperObject* wrapper = jsAs<JsWrapperObject>(object);
    return wrapper->hostClass->indexFn(reinterpret_cast<PrJsRealm*>(realm), wrapper->handle, key.value, out);
}

// A named properties object's named property (webidl/#named-properties-object-getownproperty): the value that its host
// answers for `key`, unless an object above it on its prototype chain has an own property of the name, which the named
// property visibility algorithm hides it behind (webidl/#dfn-named-property-visibility). Returns false if it has none.
bool namedOwn(JsRealm* realm, const JsObject* object, JsKey key, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    if (object->objectClass != JsObjectClass_NamedProperties || (!key.isIndex && jsNameIsSymbol(key.value)))
        return false;
    for (JsObject* p = object->proto; p != nullptr; p = p->proto) {
        JsProperty found = jsFindOwn(heap, p, key);
        if (found.value != nullptr || found.flags != 0)
            return false;
    }
    const JsInternalObject* named = jsAs<JsInternalObject>(object);
    PrRawString text = jsKeyText(heap, key);
    bool found = named->namedFn(named->nativeContext, reinterpret_cast<PrJsRealm*>(realm), prRawStringView(&text), out);
    prRawStringReset(&text);
    return found;
}

// Returns true if `key` would name a named property of a wrapper whose class has them (PrJsHostClass::namedFn): a
// string, which is no index of a class with indexed properties.
bool hostNames(const JsObject* object, JsKey key) {
    const PrJsHostClass* hostClass = jsHostClassOf(object);
    return hostClass != nullptr && hostClass->namedFn != nullptr &&
        (key.isIndex || !jsNameIsSymbol(key.value)) && !hostIndexes(object, key);
}

// A wrapper's named property, as LegacyPlatformObjectGetOwnProperty (webidl/#LegacyPlatformObjectGetOwnProperty) finds
// it: the value that its class answers for a supported name that the named property visibility algorithm
// (webidl/#dfn-named-property-visibility) shows. Returns false if it has none. The visibility of a name is decided
// before the class is asked, because asking can cost a walk of the host's items, as a collection's does, and the names
// that a prototype hides, such as a collection's length and item, are the names that script reads most.
bool hostNamed(JsRealm* realm, JsObject* object, JsKey key, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    if (!hostNames(object, key) || jsFindOwn(heap, object, key).value != nullptr)
        return false;
    const JsWrapperObject* wrapper = jsAs<JsWrapperObject>(object);
    const PrJsHostClass* hostClass = wrapper->hostClass;
    if ((hostClass->namedFlags & PrJsNamedFlag_OverrideBuiltIns) == 0) {
        for (JsObject* p = object->proto; p != nullptr; p = p->proto) {
            if (p->objectClass != JsObjectClass_NamedProperties && jsFindOwn(heap, p, key).value != nullptr)
                return false;
        }
    }
    PrRawString text = jsKeyText(heap, key);
    bool named = hostClass->namedFn(reinterpret_cast<PrJsRealm*>(realm), wrapper->handle, prRawStringView(&text), out);
    prRawStringReset(&text);
    return named;
}

// Returns true if the host answers for some of the object's own properties: a wrapper, whose class may have indexed or
// named properties, or a named properties object.
inline bool hostAnswers(const JsObject* object) {
    return object->objectClass == JsObjectClass_Wrapper || object->objectClass == JsObjectClass_NamedProperties;
}

// An own property that the host answers for: an index of a host collection, or a named property of a named properties
// object or of a wrapper. Returns false if the host answers for none.
bool hostOwn(JsRealm* realm, JsObject* object, JsKey key, PrJsValue* out) {
    return hostAnswers(object) &&
        (hostIndexed(realm, object, key, out) || namedOwn(realm, object, key, out) || hostNamed(realm, object, key, out));
}

// Calls a wrapper's named property setter or deleter, which its class must have. Returns false if it threw.
bool hostNamedSet(JsRealm* realm, const JsObject* object, JsKey key, PrJsValue value) {
    const JsWrapperObject* wrapper = jsAs<JsWrapperObject>(object);
    PrRawString text = jsKeyText(realm->heap, key);
    bool ok =
        wrapper->hostClass->namedSetFn(reinterpret_cast<PrJsRealm*>(realm), wrapper->handle, prRawStringView(&text), value);
    prRawStringReset(&text);
    return ok;
}

bool hostNamedDelete(JsRealm* realm, const JsObject* object, JsKey key) {
    const JsWrapperObject* wrapper = jsAs<JsWrapperObject>(object);
    PrRawString text = jsKeyText(realm->heap, key);
    bool ok = wrapper->hostClass->namedDeleteFn(reinterpret_cast<PrJsRealm*>(realm), wrapper->handle,
        prRawStringView(&text));
    prRawStringReset(&text);
    return ok;
}

// Calls a host collection's indexed property setter, which its class must have. Returns false if it threw.
bool hostIndexSet(JsRealm* realm, const JsObject* object, JsKey key, PrJsValue value) {
    const JsWrapperObject* wrapper = jsAs<JsWrapperObject>(object);
    return wrapper->hostClass->indexSetFn(reinterpret_cast<PrJsRealm*>(realm), wrapper->handle, key.value, value);
}

JsString* literal(JsHeap* heap, PrStringView text) {
    return jsStringFromText(heap, text);
}

// The integer part of a number modulo 2^32, of which ToInt32 (ecma262/#sec-toint32) and ToUint32
// (ecma262/#sec-touint32) take their bits.
double toInteger32Bits(double number) {
    if (!prF64IsFinite(number) || number == 0)
        return 0;
    double truncated = prF64Trunc(number);
    double modulo = prF64Fmod(truncated, 4294967296.0);
    if (modulo < 0)
        modulo += 4294967296.0;
    return modulo;
}

int32_t toInt32(double number) {
    double bits = toInteger32Bits(number);
    return int32_t(uint32_t(bits));
}

uint32_t toUint32(double number) {
    return uint32_t(toInteger32Bits(number));
}

// Returns true if `value` is a number that is an array index, and writes the index.
bool indexOf(PrJsValue value, uint32_t* out) {
    if (!jsIsNumber(value))
        return false;
    double number = jsNumberOf(value);
    if (!(number >= 0 && number < 4294967295.0) || double(uint32_t(number)) != number)
        return false;
    *out = uint32_t(number);
    return true;
}

// Reads element `index` of an array's dense elements or of a typed array, which no property lookup needs. Returns false
// where the element needs one.
bool readElement(PrJsValue base, uint32_t index, PrJsValue* out) {
    JsObject* object = jsObjectOf(base);
    if (object == nullptr)
        return false;
    if (object->objectClass == JsObjectClass_Array) {
        const JsArrayObject* array = jsAs<JsArrayObject>(object);
        if (index >= array->elements.count || jsIsHole(array->elements.data[index]))
            return false;
        *out = array->elements.data[index];
        return true;
    }
    if (object->objectClass == JsObjectClass_TypedArray) {
        *out = jsTypedArrayGet(jsCellHeap(object), jsAs<JsInternalObject>(object), double(index));
        return true;
    }
    return false;
}

// Writes element `index` of an array where its storage decides the write (jsArrayWriteElement), or a typed array's
// element. Returns false where the write needs a property lookup, and otherwise writes whether it succeeded.
bool writeElement(JsRealm* realm, PrJsValue base, uint32_t index, PrJsValue value, bool* ok) {
    JsObject* object = jsObjectOf(base);
    if (object == nullptr)
        return false;
    if (object->objectClass == JsObjectClass_Array) {
        *ok = true;
        return jsArrayWriteElement(object, index, value);
    }
    // An immutable buffer's element refuses the write, which the lookup reports.
    if (object->objectClass == JsObjectClass_TypedArray && !jsViewImmutable(jsAs<JsInternalObject>(object))) {
        *ok = jsTypedArraySet(realm, jsAs<JsInternalObject>(object), double(index), value);
        return true;
    }
    return false;
}

// Returns true if `object` is a typed array and `key` one of its numeric keys, and writes the key's number.
bool typedArrayKey(const JsHeap* heap, const JsObject* object, JsKey key, double* out) {
    return object->objectClass == JsObjectClass_TypedArray && jsTypedArrayKey(heap, key, out);
}

// The receiver of a sloppy function, as OrdinaryCallBindThis (ecma262/#sec-ordinarycallbindthis) binds it: the realm's
// global this value for undefined or null, and an object for a primitive.
bool sloppyThis(JsRealm* realm, PrJsValue value, PrJsValue* out) {
    if (jsIsNullish(value)) {
        *out = jsCellValue(realm->globalThisValue());
        return true;
    }
    if (jsObjectOf(value) != nullptr) {
        *out = value;
        return true;
    }
    JsObject* object = nullptr;
    if (!jsToObject(realm, value, &object))
        return false;
    *out = jsCellValue(object);
    return true;
}

JsObject* prototypeOf(JsRealm* realm, PrJsValue value) {
    if (jsStringOf(value) != nullptr)
        return realm->stringPrototype;
    if (jsSymbolOf(value) != nullptr)
        return realm->symbolPrototype;
    if (jsIsNumber(value))
        return realm->numberPrototype;
    if (jsIsBool(value))
        return realm->booleanPrototype;
    if (jsIsBigInt(value))
        return realm->bigIntPrototype;
    return realm->objectPrototype;
}

// Reads an own property of `object`, which is found, through its getter if it has one. The getter of an accessor's
// value, if it is a host function, or null.
JsNativeObject* PR_NULLABLE hostGetter(PrJsValue accessorValue) {
    const JsAccessor* accessor = static_cast<const JsAccessor*>(jsCellOf(accessorValue));
    JsObject* getter = jsObjectOf(accessor->getter);
    if (getter == nullptr || getter->objectClass != JsObjectClass_Native)
        return nullptr;
    JsNativeObject* native = jsAs<JsNativeObject>(getter);
    return native->hostFn != nullptr ? native : nullptr;
}

// Reads a host getter's result by its fast form (PrJsHandleGetter) where it can: the receiver is of its class, and the
// result is null or has a wrapper. Returns false where the getter must run.
bool handleGet(const JsNativeObject* getter, const JsObject* receiver, PrJsValue* out) {
    const PrJsHandleGetter* fast = getter->handleGetter;
    if (fast == nullptr)
        return false;
    const PrJsHostClass* at = jsHostClassOf(receiver);
    while (at != nullptr && at != fast->thisClass)
        at = at->parent;
    if (at == nullptr)
        return false;
    void* handle = fast->fn(jsAs<JsWrapperObject>(receiver)->handle);
    if (handle == nullptr) {
        *out = kJsNull;
        return true;
    }
    void* wrapper = *fast->resultClass->wrapperSlotFn(handle);
    if (wrapper == nullptr)
        return false;
    *out = jsCellValue(static_cast<JsObject*>(wrapper));
    return true;
}

// Leaves the host's scope around a call that threw, with its exception set aside while the scope's steps run.
PR_NOINLINE void leaveThrown(JsHeap* heap, const PrJsHostCallScope& scope) {
    PrJsValue exception = heap->exception;
    bool terminating = heap->terminating;
    jsScopeKeep(heap, exception);
    heap->hasException = false;
    heap->exception = kJsUndefined;
    heap->terminating = false;
    scope.leave(scope.context);
    heap->exception = exception;
    heap->hasException = true;
    heap->terminating = terminating;
}

// A host constructor that new reaches through another constructor, as a class that extends it, makes its object from
// that constructor's prototype (webidl/#internally-create-a-new-object-implementing-the-interface). An object that does
// not have the constructor's own prototype is one that the host made from new.target already.
bool adoptNewTarget(JsCallInfo* call) {
    JsObject* made = jsObjectOf(call->result);
    if (!call->construct || made == nullptr || call->newTarget == jsCellValue(call->callee))
        return true;
    JsProperty own = jsFindOwn(call->heap, call->callee, jsKeyName(call->heap->namePrototype));
    if (own.value == nullptr || (own.flags & JsPropertyFlag_Accessor) != 0 || jsObjectOf(*own.value) != made->proto)
        return true;
    PrJsValue prototype = kJsUndefined;
    if (!jsGet(call->realm, call->newTarget, jsKeyName(call->heap->namePrototype), &prototype))
        return false;
    if (JsObject* object = jsObjectOf(prototype))
        jsObjectSetProto(call->heap, made, object);
    return true;
}

// A host function whose type is a promise type returns a promise rejected with what it threw
// (PrJsMemberFlag_ReturnsPromise), however script reaches it. Returns true if it made one; an exception that terminates
// stays pending.
bool rejectInstead(JsHeap* heap, const JsNativeObject* function, JsCallInfo* call) {
    if (!function->returnsPromise || heap->terminating)
        return false;
    // The promise is made while the heap holds the exception, which keeps it alive.
    JsInternalObject* promise = jsPromiseCreate(call->realm);
    jsPromiseReject(call->realm, promise, jsExceptionTake(heap));
    call->result = jsCellValue(promise);
    return true;
}

// Calls a host function, within the scope that its realm's host has around its calls, if it has one and the function is
// no getter.
inline bool callHostFn(JsHeap* heap, const JsNativeObject* function, JsCallInfo* call) {
    const PrJsHostCallScope& scope = call->realm->hostCallScope;
    if (scope.enter == nullptr || function->getter) {
        return function->hostFn(function->nativeContext, reinterpret_cast<PrJsCall*>(call)) && adoptNewTarget(call);
    }
    scope.enter(scope.context);
    bool ok = function->hostFn(function->nativeContext, reinterpret_cast<PrJsCall*>(call)) && adoptNewTarget(call);
    if (heap->hasException)
        leaveThrown(heap, scope);
    else
        scope.leave(scope.context);
    return ok;
}

// Calls a host function as a getter of `receiver`. It is callNative without the checks that a getter does not need: it
// takes no arguments, any script that it runs checks the native stack where it begins, and a getter has none of the
// steps of the host's scope around calls.
bool callHostGetter(JsRealm* realm, JsNativeObject* getter, PrJsValue receiver, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    JsCallInfo call = {
        .heap = heap,
        .realm = getter->realm != nullptr ? getter->realm : realm,
        .callee = getter,
        .receiver = receiver,
        .newTarget = kJsUndefined,
    };
    uint32_t mark = heap->scope.count;
    ++heap->depth;
    bool ok = getter->hostFn(getter->nativeContext, reinterpret_cast<PrJsCall*>(&call));
    if (!ok)
        ok = rejectInstead(heap, getter, &call);
    --heap->depth;
    jsScopeRestore(heap, mark);
    *out = call.result;
    jsScopeKeep(heap, *out);
    return ok;
}

bool readFound(JsRealm* realm, JsObject* object, const JsProperty& found, PrJsValue receiver, JsKey key, PrJsValue* out) {
    if (found.value == nullptr) {
        // A String object's character.
        const JsString* string = jsStringOf(jsAs<JsInternalObject>(object)->primitive);
        *out = jsCellValue(jsStringSlice(realm->heap, string, key.value, key.value + 1));
        return true;
    }
    if ((found.flags & JsPropertyFlag_Accessor) == 0) {
        *out = *found.value;
        return true;
    }
    const JsAccessor* accessor = static_cast<const JsAccessor*>(jsCellOf(*found.value));
    if (jsIsUndefined(accessor->getter)) {
        *out = kJsUndefined;
        return true;
    }
    return jsCall(realm, accessor->getter, receiver, nullptr, 0, out);
}

// Throws a TypeError of `message` followed by the key's text and a closing quote.
bool throwKeyed(JsRealm* realm, PrStringView message, JsKey key) {
    PrRawString text = prRawStringCopy(message);
    PrRawString name = jsKeyText(realm->heap, key);
    prRawStringAppend(&text, prRawStringView(&name));
    prRawStringAppend(&text, "'");
    bool ok = jsThrow(realm, PrJsErrorKind_TypeError, prRawStringView(&text));
    prRawStringReset(&name);
    prRawStringReset(&text);
    return ok;
}

bool isArrayLength(const JsHeap* heap, const JsObject* object, JsKey key) {
    return !key.isIndex && key.value == heap->nameLength && object->objectClass == JsObjectClass_Array;
}

// An array's length as ArraySetLength (ecma262/#sec-arraysetlength) converts one: ToUint32, which ToNumber must equal.
bool arrayLengthOf(JsRealm* realm, PrJsValue value, uint32_t* out) {
    double number = 0;
    double again = 0;
    if (!jsToNumber(realm, value, &number) || !jsToNumber(realm, value, &again))
        return false;
    *out = toUint32(number);
    if (double(*out) != again)
        return jsThrow(realm, PrJsErrorKind_RangeError, "invalid array length");
    return true;
}

// A set of an array's length: ArraySetLength of a value alone. Writes whether it succeeded, which a length that the
// conversion left read-only, or an element that cannot be deleted, keeps it from.
bool setArrayLength(JsRealm* realm, JsObject* array, PrJsValue value, bool* done) {
    uint32_t length = 0;
    if (!arrayLengthOf(realm, value, &length))
        return false;
    *done = !array->lengthReadOnly && jsArrayShrink(array, length);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Arithmetic

// ToNumeric (ecma262/#sec-tonumeric) of a value that is a primitive: the BigInt itself, or the number.
bool primitiveToNumeric(JsRealm* realm, PrJsValue primitive, PrJsValue* out) {
    if (jsIsNumber(primitive) || jsIsBigInt(primitive)) {
        *out = primitive;
        return true;
    }
    double number = 0;
    if (!jsToNumber(realm, primitive, &number))
        return false;
    *out = jsNumber(number);
    return true;
}

// Number::remainder (ecma262/#sec-numeric-types-number-remainder).
double modulo(double x, double y) {
    if (y == 0 || !prF64IsFinite(x) || prF64IsNan(y))
        return kPrF64Nan;
    if (!prF64IsFinite(y))
        return x;
    if (x == 0)
        return x;
    // Integers, which most remainders are of, take an integer division, which is exact below 2^53 and far faster than
    // fmod. The remainder has the dividend's sign, as fmod's does.
    constexpr double kExact = 9007199254740992.0;
    if (x > -kExact && x < kExact && y > -kExact && y < kExact) {
        int64_t xi = int64_t(x);
        int64_t yi = int64_t(y);
        if (double(xi) == x && double(yi) == y) {
            int64_t remainder = xi % yi;
            return remainder == 0 && x < 0 ? -0.0 : double(remainder);
        }
    }
    double result = prF64Fmod(x, y);
    // fmod keeps the sign of x, as the language requires, including a negative zero.
    if (result == 0 && x < 0)
        return -0.0;
    return result;
}

// Number::exponentiate (ecma262/#sec-numeric-types-number-exponentiate).
double power(double base, double exponent) {
    if (prF64IsNan(exponent))
        return kPrF64Nan;
    if (exponent == 0)
        return 1;
    if ((base == 1 || base == -1) && !prF64IsFinite(exponent))
        return kPrF64Nan;
    return prF64Pow(base, exponent);
}

// A binary numeric operator's result on two numbers, from Sub to BitXor.
template <JsOp kOp>
PR_FORCE_INLINE double numberResult(double x, double y) {
    switch (kOp) {
        case JsOp_Sub:
            return x - y;
        case JsOp_Mul:
            return x * y;
        case JsOp_Div:
            return x / y;
        case JsOp_Mod:
            return modulo(x, y);
        case JsOp_Exp:
            return power(x, y);
        case JsOp_Shl:
            return int32_t(uint32_t(toInt32(x)) << (toUint32(y) & 31));
        case JsOp_Shr:
            return toInt32(x) >> (toUint32(y) & 31);
        case JsOp_Ushr:
            return toUint32(x) >> (toUint32(y) & 31);
        case JsOp_BitAnd:
            return toInt32(x) & toInt32(y);
        case JsOp_BitOr:
            return toInt32(x) | toInt32(y);
        default:
            return toInt32(x) ^ toInt32(y);
    }
}

// The BigInt operator of a binary numeric operator, from Add to BitXor.
JsBigIntOp bigIntOp(JsOp op) {
    switch (op) {
        case JsOp_Add:
            return JsBigIntOp_Add;
        case JsOp_Sub:
            return JsBigIntOp_Sub;
        case JsOp_Mul:
            return JsBigIntOp_Mul;
        case JsOp_Div:
            return JsBigIntOp_Div;
        case JsOp_Mod:
            return JsBigIntOp_Mod;
        case JsOp_Exp:
            return JsBigIntOp_Exp;
        case JsOp_Shl:
            return JsBigIntOp_Shl;
        case JsOp_Shr:
            return JsBigIntOp_Shr;
        case JsOp_Ushr:
            return JsBigIntOp_Ushr;
        case JsOp_BitAnd:
            return JsBigIntOp_BitAnd;
        case JsOp_BitOr:
            return JsBigIntOp_BitOr;
        default:
            return JsBigIntOp_BitXor;
    }
}

// A binary numeric operator on two numeric values (ApplyStringOrNumericBinaryOperator,
// ecma262/#sec-applystringornumericbinaryoperator, past its strings): two numbers, or two BigInts. A number and a
// BigInt together are a TypeError.
template <JsOp kOp>
bool numericResult(JsRealm* realm, PrJsValue x, PrJsValue y, PrJsValue* out) {
    bool xBig = jsIsBigInt(x);
    if (xBig != jsIsBigInt(y))
        return jsThrow(realm, PrJsErrorKind_TypeError, "cannot mix BigInt and other types, use explicit conversions");
    if (xBig)
        return jsBigIntBinary(realm, bigIntOp(kOp), x, y, out);
    if (kOp == JsOp_Add)
        *out = jsNumber(jsNumberOf(x) + jsNumberOf(y));
    else
        *out = jsNumber(numberResult<kOp>(jsNumberOf(x), jsNumberOf(y)));
    return true;
}

// A binary numeric operator from Sub to BitXor on any two values, which are not both numbers.
template <JsOp kOp>
PR_NOINLINE bool numericSlow(JsRealm* realm, PrJsValue a, PrJsValue b, PrJsValue* out) {
    PrJsValue x = kJsUndefined;
    PrJsValue y = kJsUndefined;
    return jsToNumeric(realm, a, &x) && jsToNumeric(realm, b, &y) && numericResult<kOp>(realm, x, y, out);
}

// The + of ApplyStringOrNumericBinaryOperator (ecma262/#sec-applystringornumericbinaryoperator).
bool add(JsRealm* realm, PrJsValue a, PrJsValue b, PrJsValue* out) {
    if (jsIsNumber(a) && jsIsNumber(b)) {
        *out = jsNumber(jsNumberOf(a) + jsNumberOf(b));
        return true;
    }
    PrJsValue left = kJsUndefined;
    PrJsValue right = kJsUndefined;
    if (!jsToPrimitive(realm, a, PrJsPreferredType_Default, &left) ||
            !jsToPrimitive(realm, b, PrJsPreferredType_Default, &right))
        return false;
    if (jsStringOf(left) != nullptr || jsStringOf(right) != nullptr) {
        JsString* x = nullptr;
        JsString* y = nullptr;
        if (!jsToString(realm, left, &x) || !jsToString(realm, right, &y))
            return false;
        JsString* joined = jsStringConcat(realm, x, y);
        if (joined == nullptr)
            return false;
        *out = jsCellValue(joined);
        return true;
    }
    PrJsValue x = kJsUndefined;
    PrJsValue y = kJsUndefined;
    return primitiveToNumeric(realm, left, &x) && primitiveToNumeric(realm, right, &y) &&
        numericResult<JsOp_Add>(realm, x, y, out);
}

// IsLessThan (ecma262/#sec-islessthan): 1 if a < b, 0 if not, and -1 if either is NaN (undefined).
bool lessThan(JsRealm* realm, PrJsValue a, PrJsValue b, bool leftFirst, int* out) {
    PrJsValue x = kJsUndefined;
    PrJsValue y = kJsUndefined;
    if (leftFirst) {
        if (!jsToPrimitive(realm, a, PrJsPreferredType_Number, &x) || !jsToPrimitive(realm, b, PrJsPreferredType_Number, &y))
            return false;
    } else {
        if (!jsToPrimitive(realm, b, PrJsPreferredType_Number, &y) || !jsToPrimitive(realm, a, PrJsPreferredType_Number, &x))
            return false;
    }
    const JsString* sx = jsStringOf(x);
    const JsString* sy = jsStringOf(y);
    if (sx != nullptr && sy != nullptr) {
        *out = jsStringCompare(sx, sy) < 0 ? 1 : 0;
        return true;
    }
    // A string beside a BigInt compares as the BigInt that it spells, or is undefined if it spells none.
    if (jsIsBigInt(x) && sy != nullptr) {
        if (!jsStringToBigInt(realm->heap, sy, &y)) {
            *out = -1;
            return true;
        }
    } else if (jsIsBigInt(y) && sx != nullptr) {
        if (!jsStringToBigInt(realm->heap, sx, &x)) {
            *out = -1;
            return true;
        }
    }
    PrJsValue nx = kJsUndefined;
    PrJsValue ny = kJsUndefined;
    if (!primitiveToNumeric(realm, x, &nx) || !primitiveToNumeric(realm, y, &ny))
        return false;
    bool xBig = jsIsBigInt(nx);
    bool yBig = jsIsBigInt(ny);
    int order = 0;
    if (xBig && yBig) {
        order = jsBigIntCompare(nx, ny);
    } else if (xBig) {
        order = jsBigIntCompareNumber(nx, jsNumberOf(ny));
    } else if (yBig) {
        order = jsBigIntCompareNumber(ny, jsNumberOf(nx));
        if (order != kJsUnordered)
            order = -order;
    } else {
        double left = jsNumberOf(nx);
        double right = jsNumberOf(ny);
        order = prF64IsNan(left) || prF64IsNan(right) ? kJsUnordered : left < right ? -1 : 0;
    }
    *out = order == kJsUnordered ? -1 : order < 0 ? 1 : 0;
    return true;
}

// IsLooselyEqual (ecma262/#sec-islooselyequal) of two primitives, at least one of them a BigInt, and neither null,
// undefined or a symbol: a boolean compares as a number, and a string as the BigInt that it spells.
bool looseEqualsBigInt(JsRealm* realm, PrJsValue a, PrJsValue b, bool* out) {
    if (jsIsBigInt(b)) {
        PrJsValue t = a;
        a = b;
        b = t;
    }
    if (jsIsBool(b))
        b = jsNumber(b.bits == kJsTrueBits ? 1 : 0);
    if (const JsString* string = jsStringOf(b)) {
        PrJsValue parsed = kJsUndefined;
        *out = jsStringToBigInt(realm->heap, string, &parsed) && jsBigIntEquals(a, parsed);
        return true;
    }
    if (jsIsBigInt(b))
        *out = jsBigIntEquals(a, b);
    else
        *out = jsBigIntCompareNumber(a, jsNumberOf(b)) == 0;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Frames

JsEnvironment* pushEnvironment(JsHeap* heap, JsEnvironment* PR_NULLABLE parent, uint32_t size) {
    JsEnvironment* environment = static_cast<JsEnvironment*>(
        jsAllocate(heap, JsCellKind_Environment, sizeof(JsEnvironment)));
    environment->parent = parent;
    environment->variables.resize(size);
    for (uint32_t i = 0; i < size; ++i)
        environment->variables.data[i] = kJsUndefined;
    return environment;
}

JsEnvironment* environmentAt(JsEnvironment* environment, uint32_t depth) {
    for (uint32_t i = 0; i < depth; ++i)
        environment = environment->parent;
    return environment;
}

// A function's arguments object. A sloppy function of simple parameters that reads it, whose code maps its parameters
// (JsCode::mappedArguments), has a mapped one (ecma262/#sec-createmappedargumentsobject) of the parameters in
// `environment`, the function's own; any other function, or a call without `environment`, has an unmapped one
// (ecma262/#sec-createunmappedargumentsobject). Its callee is the function in sloppy code of simple parameters, and
// otherwise an accessor of %ThrowTypeError%.
JsObject* argumentsObject(JsFrame* frame, JsEnvironment* PR_NULLABLE environment) {
    JsHeap* heap = frame->realm->heap;
    const RawArray<uint32_t>& mapped = frame->code->mappedArguments;
    bool maps = mapped.count != 0 && environment != nullptr;
    JsObjectClass objectClass = maps ? JsObjectClass_MappedArguments : JsObjectClass_Arguments;
    JsObject* arguments = jsObjectCreate(heap, frame->realm->objectPrototype, objectClass);
    for (uint32_t i = 0; i < frame->argc; ++i)
        jsDefineOwn(heap, arguments, jsKeyIndex(i), frame->args[i], JsPropertyFlag_Default);
    jsDefineOwn(heap, arguments, jsKeyName(heap->nameLength), jsNumber(frame->argc), JsPropertyFlag_Hidden);
    constexpr JsCodeFlags kMapped = JsCodeFlag_SimpleParameters;
    if ((frame->code->flags & (JsCodeFlag_Strict | kMapped)) == kMapped && frame->callee != nullptr) {
        jsDefineOwn(heap, arguments, jsKeyName(heap->nameCallee), jsCellValue(frame->callee), JsPropertyFlag_Hidden);
    } else {
        JsAccessor* callee = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
        callee->getter = jsCellValue(frame->realm->throwTypeError);
        callee->setter = jsCellValue(frame->realm->throwTypeError);
        jsDefineOwn(heap, arguments, jsKeyName(heap->nameCallee), jsCellValue(callee), JsPropertyFlag_Accessor);
    }
    jsDefineOwn(heap, arguments, jsWellKnownKey(heap, JsWellKnown_Iterator), jsCellValue(frame->realm->arrayValues),
        JsPropertyFlag_Hidden);
    // Each element of an argument that a parameter takes maps to the parameter's slot, which the call filled before it
    // made its arguments.
    if (objectClass == JsObjectClass_MappedArguments) {
        JsInternalObject* internal = jsAs<JsInternalObject>(arguments);
        internal->environment = environment;
        uint32_t count = frame->argc < mapped.count ? frame->argc : mapped.count;
        internal->elements.resize(count);
        for (uint32_t i = 0; i < count; ++i)
            internal->elements.data[i] = mapped.data[i] != kJsNone ? jsNumber(mapped.data[i]) : kJsHole;
    }
    return arguments;
}

// The arguments of a call: `count` registers from `first`, or for a spread, the elements of the array in `first`.
void callArguments(PrJsValue* r, uint32_t first, uint32_t count, const PrJsValue* PR_NULLABLE* PR_NONNULL args,
        uint32_t* argc) {
    if (count != kJsSpreadArguments) {
        *args = r + first;
        *argc = count;
        return;
    }
    const JsArrayObject* array = jsAs<JsArrayObject>(jsObjectOf(r[first]));
    *args = array->elements.data;
    *argc = uint32_t(array->length);
}

// Pushes each value of an iterable onto an array, for a spread, as ArrayAccumulation
// (ecma262/#sec-runtime-semantics-arrayaccumulation) does.
bool arraySpread(JsRealm* realm, JsObject* array, PrJsValue iterable) {
    JsIteratorRecord record = {};
    if (!jsGetIterator(realm, iterable, &record))
        return false;
    // Each value is the array's once pushed, which the scope then keeps no longer.
    uint32_t mark = realm->heap->scope.count;
    for (;; jsScopeRestore(realm->heap, mark)) {
        PrJsValue value = kJsUndefined;
        bool done = false;
        if (!jsCheckInterrupt(realm) || !jsIteratorStep(realm, record, &value, &done))
            return false;
        if (done)
            return true;
        jsArrayPush(array, value);
    }
}

// CopyDataProperties (ecma262/#sec-copydataproperties): the own enumerable properties of `source`, but those whose keys
// the array `excluded` holds.
bool copyDataProperties(JsRealm* realm, JsObject* target, PrJsValue source, JsArrayObject* PR_NULLABLE excluded) {
    if (jsIsNullish(source))
        return true;
    JsObject* from = nullptr;
    if (!jsToObject(realm, source, &from))
        return false;
    RawArray<JsKey> skip{};
    bool ok = true;
    for (uint32_t i = 0; excluded != nullptr && i < excluded->elements.count && ok; ++i) {
        JsKey key = {};
        ok = jsToPropertyKey(realm, excluded->elements.data[i], &key);
        skip.push(key);
    }
    // Each key's descriptor is read just before its value, as a proxy's traps observe.
    RawArray<JsKey> keys{};
    ok = ok && jsOwnPropertyKeys(realm, from, &keys);
    for (uint32_t i = 0; i < keys.count && ok; ++i) {
        JsKey key = keys.data[i];
        bool skipped = false;
        for (uint32_t k = 0; k < skip.count && !skipped; ++k)
            skipped = skip.data[k].isIndex == key.isIndex && skip.data[k].value == key.value;
        JsDescriptor descriptor = {};
        if (skipped || !(ok = jsGetOwnProperty(realm, from, key, &descriptor)) || descriptor.fields == 0 ||
                !descriptor.enumerable)
            continue;
        PrJsValue value = kJsUndefined;
        ok = jsGet(realm, jsCellValue(from), key, &value) && jsCreateDataProperty(realm, target, key, value);
    }
    keys.reset();
    skip.reset();
    return ok;
}

// Saves a generator's frame, which resumes at `pc`.
void suspend(JsInternalObject* generator, const PrJsValue* r, uint32_t count, JsEnvironment* PR_NULLABLE environment,
        uint32_t pc) {
    jsWriteBarrier(generator);
    generator->elements.resize(count);
    prMemCopy(generator->elements.data, r, size_t(count) * sizeof(PrJsValue));
    generator->environment = environment;
    generator->length = pc;
}

// Collects the enumerable string keys of an object and its prototypes, each once, for a for-in loop
// (EnumerateObjectProperties, ecma262/#sec-enumerate-object-properties), through their internal methods.
bool keysIterator(JsRealm* realm, JsObject* PR_NULLABLE object, JsObject** out) {
    JsHeap* heap = realm->heap;
    JsInternalObject* iterator = jsObjectCreateAs<JsInternalObject>(heap, nullptr, JsObjectClass_KeysIterator);
    iterator->target = object;
    *out = iterator;
    // The keys seen, by their table keys, so that a key that an object nearer the start has hides those after it at
    // once, however many keys there are.
    JsHashTable seen{};
    bool ok = true;
    for (JsObject* o = object; o != nullptr && ok;) {
        // A proxy's traps can unlink the object from the chain that reached it, so the scope keeps it while the walk
        // reads it.
        jsScopeKeep(heap, jsCellValue(o));
        RawArray<JsKey> keys{};
        ok = jsOwnPropertyKeys(realm, o, &keys);
        for (uint32_t i = 0; i < keys.count && ok; ++i) {
            JsKey key = keys.data[i];
            if (!key.isIndex && jsNameIsSymbol(key.value))
                continue;
            if (seen.find(jsKeyTableKey(key)) != kArrayMissing)
                continue;
            ok = jsCheckInterrupt(realm);
            JsDescriptor descriptor = {};
            ok = ok && jsGetOwnProperty(realm, o, key, &descriptor);
            if (!ok || descriptor.fields == 0)
                continue;
            seen.findOrInsert(jsKeyTableKey(key), 0);
            // A proxy's traps run script, which can make the iterator old. Each key goes with the object that has it,
            // which the step asks again.
            if (descriptor.enumerable) {
                iterator->elements.push(jsKeyValue(heap, key));
                iterator->elements.push(jsCellValue(o));
                jsWriteBarrier(iterator);
            }
        }
        keys.reset();
        ok = ok && jsGetPrototypeOf(realm, o, &o);
    }
    seen.reset();
    return ok;
}

// The step of a for-in loop's iterator, as %ForInIteratorPrototype%.next (ecma262/#sec-%foriniteratorprototype%.next)
// takes it.
bool keysNext(JsRealm* realm, JsInternalObject* iterator, PrJsValue* out, bool* done) {
    while (iterator->length + 1 < iterator->elements.count) {
        PrJsValue key = iterator->elements.data[iterator->length];
        JsObject* owner = jsObjectOf(iterator->elements.data[iterator->length + 1]);
        iterator->length += 2;
        // A key that its object deleted during the loop is skipped. A proxy's key is as its traps gave it: asking again
        // would run them again, which EnumerateObjectProperties does not (ecma262/#sec-enumerate-object-properties).
        bool has = owner->objectClass == JsObjectClass_Proxy;
        if (!has) {
            JsDescriptor descriptor = {};
            if (!jsGetOwnProperty(realm, owner, jsKeyOf(realm->heap, jsStringOf(key)), &descriptor))
                return false;
            has = descriptor.fields != 0;
        }
        if (has) {
            *out = key;
            *done = false;
            return true;
        }
    }
    *done = true;
    return true;
}

bool execute(JsFrame* frame, PrJsValue* out);

// The safepoints between the questions to an interrupt function.
constexpr uint32_t kInterruptInterval = 1024;

// Pushes a bound function's arguments and then a call's onto the stack, whose room the caller checked. The call's may
// be registers below the stack's top.
void pushBound(JsHeap* heap, const JsBoundObject* function, const PrJsValue* PR_NULLABLE args, uint32_t argc) {
    PrJsValue* top = heap->stack.data + heap->stack.count;
    uint32_t bound = function->elements.count;
    if (bound != 0)
        prMemCopy(top, function->elements.data, size_t(bound) * sizeof(PrJsValue));
    if (argc != 0)
        prMemCopy(top + bound, args, size_t(argc) * sizeof(PrJsValue));
    heap->stack.count += bound + argc;
}

// The text of an error's data property `name`, which it has or inherits, or `fallback` if that is no string. No getter
// runs, as a stack trace reads the error.
PrStringView errorText(JsHeap* heap, JsObject* error, uint32_t name, PrStringView fallback) {
    for (JsObject* o = error; o != nullptr; o = o->proto) {
        if (o->objectClass == JsObjectClass_Proxy || o->objectClass == JsObjectClass_Forwarding)
            break;
        JsProperty found = jsFindOwn(heap, o, jsKeyName(name));
        if (found.value == nullptr)
            continue;
        const JsString* string = (found.flags & JsPropertyFlag_Accessor) == 0 ? jsStringOf(*found.value) : nullptr;
        return string != nullptr ? jsStringView(string) : fallback;
    }
    return fallback;
}

// The most frames that a stack trace lists.
constexpr uint32_t kStackFrames = 10;

// Throws an error of `kind` whose message is the name and then `suffix`.
bool throwNamed(JsRealm* realm, PrJsErrorKind kind, uint32_t name, PrStringView suffix) {
    PrRawString text = prRawStringCopy(jsStringView(jsNameString(realm->heap, name)));
    prRawStringAppend(&text, suffix);
    bool ok = jsThrow(realm, kind, prRawStringView(&text));
    prRawStringReset(&text);
    return ok;
}

// Throws a TypeError that the call at `pc` cannot call its callee, naming the callee if the code knows its name.
bool throwNotCallable(JsRealm* realm, const JsCode* code, uint32_t pc, PrStringView what) {
    const RawArray<JsCallee>& callees = code->callees;
    uint32_t at = partitionPoint(0, callees.count, [&](uint32_t i) { return callees.data[i].pc < pc; });
    if (at < callees.count && callees.data[at].pc == pc)
        return throwNamed(realm, PrJsErrorKind_TypeError, callees.data[at].name, what);
    PrRawString text = prRawStringCopy("value");
    prRawStringAppend(&text, what);
    bool ok = jsThrow(realm, PrJsErrorKind_TypeError, prRawStringView(&text));
    prRawStringReset(&text);
    return ok;
}

bool finishAsync(JsRealm* realm, JsInternalObject* state, bool ok, bool suspended, PrJsValue result);

// Calls a function of script.
bool callScript(JsRealm* realm, JsFunctionObject* function, PrJsValue receiver, const PrJsValue* PR_NULLABLE args,
        uint32_t argc, PrJsValue newTarget, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    JsRealm* calleeRealm = function->realm != nullptr ? function->realm : realm;
    if (jsStackExhausted(heap))
        return jsThrow(calleeRealm, PrJsErrorKind_RangeError, "Maximum call stack size exceeded");
    JsCode* code = function->code;
    PrJsValue thisArgument = receiver;
    if ((code->flags & (JsCodeFlag_Strict | JsCodeFlag_Arrow)) == 0 &&
            !sloppyThis(calleeRealm, receiver, &thisArgument))
        return false;
    JsFrame frame = {
        .realm = calleeRealm,
        .code = code,
        .callee = function,
        .environment = function->environment,
        .base = heap->stack.count,
        .args = args,
        .argc = argc,
    };
    if (!heap->stack.room(code->registerCount))
        return jsThrow(calleeRealm, PrJsErrorKind_RangeError, "Maximum call stack size exceeded");
    heap->stack.count += code->registerCount;
    PrJsValue* r = heap->stack.data + frame.base;
    for (uint32_t i = 0; i < code->registerCount; ++i)
        r[i] = kJsUndefined;
    r[kJsRegisterThis] = thisArgument;
    r[kJsRegisterCallee] = jsCellValue(function);
    r[kJsRegisterNewTarget] = newTarget;
    for (uint32_t i = 0; i < code->paramCount && i < argc; ++i)
        r[kJsRegisterFirstParameter + i] = args[i];
    ++heap->depth;
    bool ok = execute(&frame, out);
    --heap->depth;
    heap->stack.count = frame.base;
    if ((code->flags & (JsCodeFlag_Async | JsCodeFlag_Generator)) != JsCodeFlag_Async)
        return ok;
    // An async function's call returns its promise, which what the call returned or threw settles.
    JsInternalObject* state = frame.generator;
    if (!finishAsync(calleeRealm, state, ok, ok && frame.suspended, *out))
        return false;
    *out = state->primitive;
    jsScopeKeep(heap, *out);
    return true;
}

// Runs a suspended frame, a generator's or an async function's, with what it receives, until it suspends again or ends.
// Writes whether it suspended, and its result: what it yielded or returned.
bool runSuspended(JsRealm* realm, JsInternalObject* generator, PrJsValue value, JsResume mode, PrJsValue* out,
        bool* suspended, bool* awaiting = nullptr) {
    JsHeap* heap = realm->heap;
    JsFunctionObject* function = jsAs<JsFunctionObject>(generator->target);
    JsCode* code = generator->code;
    JsRealm* calleeRealm = function->realm != nullptr ? function->realm : realm;
    if (jsStackExhausted(heap))
        return jsThrow(calleeRealm, PrJsErrorKind_RangeError, "Maximum call stack size exceeded");
    if (!heap->stack.room(code->registerCount))
        return jsThrow(calleeRealm, PrJsErrorKind_RangeError, "Maximum call stack size exceeded");
    JsFrame frame = {
        .realm = calleeRealm,
        .code = code,
        .callee = function,
        .environment = generator->environment,
        .base = heap->stack.count,
        .pc = uint32_t(generator->length),
        .generator = generator,
    };
    heap->stack.count += code->registerCount;
    PrJsValue* r = heap->stack.data + frame.base;
    prMemCopy(r, generator->elements.data, size_t(code->registerCount) * sizeof(PrJsValue));
    if (generator->magic != JsGeneratorState_SuspendedStart) {
        // The yield or the await that suspended it takes what it receives, and the code after it acts on the mode.
        uint32_t received = code->instructions.data[frame.pc].a;
        r[received] = value;
        r[received + 1] = jsNumber(mode);
        frame.pc += 1;
    }
    generator->magic = JsGeneratorState_Executing;
    ++heap->depth;
    bool ok = execute(&frame, out);
    --heap->depth;
    heap->stack.count = frame.base;
    *suspended = ok && frame.suspended;
    if (awaiting != nullptr)
        *awaiting = *suspended && frame.awaiting;
    if (*suspended) {
        generator->magic = JsGeneratorState_SuspendedYield;
        return true;
    }
    generator->magic = JsGeneratorState_Completed;
    generator->elements.reset();
    generator->environment = nullptr;
    return ok;
}

// Resumes a suspended generator's frame with what it receives, and writes the iterator result of what it does.
bool resumeFrame(JsRealm* realm, JsInternalObject* generator, PrJsValue value, JsResume mode, PrJsValue* out) {
    PrJsValue result = kJsUndefined;
    bool suspended = false;
    if (!runSuspended(realm, generator, value, mode, &result, &suspended))
        return false;
    *out = suspended ? result : jsCellValue(jsIterResult(realm, result, true));
    return true;
}

// Settles an async function's promise once its frame ends, as AsyncBlockStart (ecma262/#sec-asyncblockstart) does: with
// what it returned, or with what it threw. A frame that suspended at an await settles nothing.
bool finishAsync(JsRealm* realm, JsInternalObject* state, bool ok, bool suspended, PrJsValue result) {
    if (suspended)
        return true;
    JsInternalObject* promise = jsAs<JsInternalObject>(jsObjectOf(state->primitive));
    state->magic = JsGeneratorState_Completed;
    state->elements.reset();
    state->environment = nullptr;
    if (ok)
        return jsPromiseResolve(realm, promise, result);
    JsHeap* heap = realm->heap;
    if (heap->terminating)
        return false;
    jsPromiseReject(realm, promise, jsExceptionTake(heap));
    return true;
}

// The functions that an Await (ecma262/#await) resumes its frame with, by the magic: the JsResume of fulfillment or
// rejection. Each holds the call's state in its target.
bool asyncResume(JsCallInfo* call) {
    JsInternalObject* state = jsAs<JsInternalObject>(call->callee->target);
    call->result = kJsUndefined;
    if (state->objectClass == JsObjectClass_AsyncGenerator)
        return jsAsyncGeneratorResume(call->realm, state, jsArg(call, 0), JsResume(call->callee->magic));
    if (state->objectClass == JsObjectClass_ModuleState)
        return jsModuleResume(call->realm, state, jsArg(call, 0), JsResume(call->callee->magic));
    PrJsValue result = kJsUndefined;
    bool suspended = false;
    bool ok = runSuspended(call->realm, state, jsArg(call, 0), JsResume(call->callee->magic), &result, &suspended);
    call->result = kJsUndefined;
    return finishAsync(call->realm, state, ok, suspended, result);
}

// Throws a TypeError that a host function was called with fewer arguments than it requires.
bool throwTooFewArguments(JsRealm* realm, JsNativeObject* function) {
    JsHeap* heap = realm->heap;
    JsProperty name = jsFindOwn(heap, function, jsKeyName(heap->nameName));
    const JsString* string = name.value != nullptr ? jsStringOf(*name.value) : nullptr;
    PrRawString text = string != nullptr ? prRawStringCopy(jsStringView(string)) : prRawStringCopy("the function");
    char digits[kPrU64TextMaxBytes];
    prRawStringAppend(&text, " requires ");
    prRawStringAppend(&text, {digits, prU64FormatDecimal(function->magic, digits)});
    prRawStringAppend(&text, function->magic == 1 ? " argument" : " arguments");
    bool ok = jsThrow(realm, PrJsErrorKind_TypeError, prRawStringView(&text));
    prRawStringReset(&text);
    return ok;
}

bool callNative(JsRealm* realm, JsNativeObject* function, PrJsValue receiver, const PrJsValue* PR_NULLABLE args,
        uint32_t argc, bool construct, PrJsValue newTarget, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    if (jsStackExhausted(heap))
        return jsThrow(realm, PrJsErrorKind_RangeError, "Maximum call stack size exceeded");
    JsCallInfo call = {
        .heap = heap,
        .realm = function->realm != nullptr ? function->realm : realm,
        .callee = function,
        .receiver = receiver,
        .args = args,
        .argc = argc,
        .construct = construct,
        .newTarget = newTarget,
    };
    uint32_t mark = heap->scope.count;
    ++heap->depth;
    bool ok = false;
    // A function throws in its own realm, as the realm that runs its steps (ecma262/#sec-built-in-function-objects).
    if (function->hostFn != nullptr && argc < function->magic)
        ok = throwTooFewArguments(call.realm, function);
    else if (function->hostFn != nullptr)
        ok = callHostFn(heap, function, &call);
    else
        ok = function->native(&call);
    if (!ok)
        ok = rejectInstead(heap, function, &call);
    // A native that called script which terminated stops its caller too, whatever it answered: the termination stays
    // pending until the outermost call returns it.
    if (ok && heap->terminating)
        ok = false;
    --heap->depth;
    jsScopeRestore(heap, mark);
    *out = call.result;
    // The result stays alive for the caller, which may hold it in a local while it runs more script.
    jsScopeKeep(heap, *out);
    return ok;
}

// Constructs with a function of script. A derived class's constructor leaves its object to its parent, which super()
// constructs; any other makes an object whose prototype is new.target's, which a class's fields go on first, and which
// the function initializes, unless it returns an object of its own.
bool constructScript(JsRealm* realm, JsFunctionObject* function, const PrJsValue* PR_NULLABLE args, uint32_t argc,
        PrJsValue newTarget, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    JsCodeFlags flags = function->code->flags;
    if ((flags & JsCodeFlag_Derived) != 0) {
        if ((flags & JsCodeFlag_DefaultConstructor) == 0)
            return callScript(realm, function, kJsHole, args, argc, newTarget, out);
        // constructor(...args) { super(...args); }, without the iteration that a spread would observe.
        PrJsValue parent = function->proto != nullptr ? jsCellValue(function->proto) : kJsNull;
        if (!jsIsConstructor(parent))
            return jsThrow(realm, PrJsErrorKind_TypeError, "the parent class is not a constructor");
        return jsConstruct(realm, parent, args, argc, newTarget, out) && jsInitializeFields(realm, jsObjectOf(*out), function);
    }
    JsObject* proto = nullptr;
    if (!jsPrototypeFromConstructor(realm, newTarget, [](const JsRealm* r) { return r->objectPrototype; }, &proto))
        return false;
    JsObject* object = jsObjectCreate(heap, proto, JsObjectClass_Plain);
    // The new object stays reachable while the constructor runs.
    if (!heap->stack.room(1))
        return jsThrow(realm, PrJsErrorKind_RangeError, "Maximum call stack size exceeded");
    uint32_t base = heap->stack.count;
    heap->stack.push(jsCellValue(object));
    PrJsValue result = kJsUndefined;
    bool ok = (flags & JsCodeFlag_ClassConstructor) == 0 || jsInitializeFields(realm, object, function);
    if (ok && (flags & JsCodeFlag_DefaultConstructor) == 0)
        ok = callScript(realm, function, jsCellValue(object), args, argc, newTarget, &result);
    heap->stack.count = base;
    if (!ok)
        return false;
    *out = jsObjectOf(result) != nullptr ? result : jsCellValue(object);
    return true;
}

// Finds the handler of the instruction at `pc`, or returns false if no try covers it.
bool findHandler(const JsCode* code, uint32_t pc, const JsHandler** out) {
    for (uint32_t i = 0; i < code->handlers.count; ++i) {
        const JsHandler& handler = code->handlers.data[i];
        if (pc >= handler.start && pc < handler.end) {
            *out = &handler;
            return true;
        }
    }
    return false;
}

// ClassDefinitionEvaluation's start: the constructor of `code`, whose prototype inherits from the heritage's, and whose
// own prototype is the heritage, or Function.prototype (ecma262/#sec-function.prototype) without one. Writes the
// constructor and its prototype to `out` and the register after it.
bool newClass(JsRealm* realm, JsEnvironment* PR_NULLABLE environment, JsCode* code, const PrJsValue* PR_NULLABLE heritage,
        PrJsValue* out) {
    JsHeap* heap = realm->heap;
    JsObject* protoParent = realm->objectPrototype;
    JsObject* constructorParent = realm->functionPrototype;
    if (heritage != nullptr) {
        if (jsIsNull(*heritage)) {
            protoParent = nullptr;
        } else {
            if (!jsIsConstructor(*heritage))
                return jsThrow(realm, PrJsErrorKind_TypeError, "a class extends what is not a constructor or null");
            PrJsValue prototype = kJsUndefined;
            if (!jsGet(realm, *heritage, jsKeyName(heap->namePrototype), &prototype))
                return false;
            if (!jsIsNull(prototype) && jsObjectOf(prototype) == nullptr)
                return jsThrow(realm, PrJsErrorKind_TypeError, "the parent class's prototype is not an object or null");
            protoParent = jsObjectOf(prototype);
            constructorParent = jsObjectOf(*heritage);
        }
    }
    JsObject* proto = jsObjectCreate(heap, protoParent, JsObjectClass_Plain);
    JsFunctionObject* constructor = jsFunctionCreate(realm, code, environment);
    jsObjectSetProto(realm->heap, constructor, constructorParent);
    constructor->home = proto;
    jsDefineOwn(heap, constructor, jsKeyName(heap->namePrototype), jsCellValue(proto), 0);
    jsDefineOwn(heap, proto, jsKeyName(heap->nameConstructor), jsCellValue(constructor), JsPropertyFlag_Hidden);
    out[0] = jsCellValue(constructor);
    out[1] = jsCellValue(proto);
    return true;
}

// Defines a class's method or accessor on `object`, which is its home object, named for its key. SetFunctionName
// (ecma262/#sec-setfunctionname) of a method: the key, after "get " or "set " for an accessor.
void nameMethod(JsHeap* heap, JsObject* function, JsKey key, JsPropertyKind kind) {
    JsString* name = jsKeyFunctionName(heap, key);
    if (kind == JsPropertyKind_Getter || kind == JsPropertyKind_Setter)
        name = jsStringAffix(heap, kind == JsPropertyKind_Getter ? "get " : "set ", name, "");
    jsDefineOwn(heap, function, jsKeyName(heap->nameName), jsCellValue(name), JsPropertyFlag_Configurable);
}

// The key of a private name, which the class's evaluation made.
JsKey jsKeyOfPrivate(PrJsValue name) {
    return jsKeyName(jsSymbolName(jsSymbolOf(name)));
}

// Returns true if the key is a private name's.
bool jsKeyIsPrivate(const JsHeap* heap, JsKey key) {
    return !key.isIndex && jsNameIsSymbol(key.value) && jsNameSymbol(heap, key.value)->isPrivate;
}

// Returns false with a TypeError pending if `object` cannot take a new private element: one that is not extensible, as
// it can take no other property (ecma262/#sec-privatefieldadd). A proxy's private elements are its own, whatever its
// target's extensibility.
bool canAddPrivate(JsRealm* realm, const JsObject* object) {
    if (object->extensible || object->objectClass == JsObjectClass_Proxy)
        return true;
    return jsThrow(realm, PrJsErrorKind_TypeError, "the object is not extensible");
}

// PrivateFieldAdd (ecma262/#sec-privatefieldadd): a private field, which an extensible object takes once.
bool privateFieldAdd(JsRealm* realm, JsObject* object, JsKey key, PrJsValue value) {
    if (jsFindOwn(realm->heap, object, key).value != nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the object has the private field already");
    if (!canAddPrivate(realm, object))
        return false;
    jsDefineOwn(realm->heap, object, key, value, JsPropertyFlag_Writable);
    return true;
}

// PrivateMethodOrAccessorAdd (ecma262/#sec-privatemethodoraccessoradd): a method is a private element that cannot be
// written, and an accessor's getter and setter join one element. `fresh` is false for the second half of a pair that
// this initialization added.
bool privateMethodAdd(JsRealm* realm, JsObject* object, JsKey key, PrJsValue function, JsPropertyKind kind, bool fresh) {
    JsHeap* heap = realm->heap;
    JsProperty found = jsFindOwn(heap, object, key);
    if (kind == JsPropertyKind_Value) {
        if (found.value != nullptr)
            return jsThrow(realm, PrJsErrorKind_TypeError, "the object has the private method already");
        if (!canAddPrivate(realm, object))
            return false;
        jsDefineOwn(heap, object, key, function, 0);
        return true;
    }
    JsAccessor* accessor = nullptr;
    if (found.value != nullptr && !fresh && (found.flags & JsPropertyFlag_Accessor) != 0) {
        accessor = static_cast<JsAccessor*>(jsCellOf(*found.value));
    } else if (found.value != nullptr) {
        return jsThrow(realm, PrJsErrorKind_TypeError, "the object has the private accessor already");
    } else {
        if (!canAddPrivate(realm, object))
            return false;
        accessor = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
        jsDefineOwn(heap, object, key, jsCellValue(accessor), JsPropertyFlag_Accessor);
    }
    (kind == JsPropertyKind_Getter ? accessor->getter : accessor->setter) = function;
    jsWriteBarrier(accessor);
    return true;
}

// MethodDefinitionEvaluation (ecma262/#sec-runtime-semantics-methoddefinitionevaluation) of a method, a getter or a
// setter, by `kind`: a method as DefineMethodProperty (ecma262/#sec-definemethodproperty) defines it.
bool defineMethod(JsRealm* realm, JsObject* object, PrJsValue keyValue, JsFunctionObject* function, JsPropertyKind kind) {
    JsHeap* heap = realm->heap;
    JsKey key = {};
    if (!jsToPropertyKey(realm, keyValue, &key))
        return false;
    // A computed key runs script, which can make the function and the accessor old.
    function->home = object;
    jsWriteBarrier(function);
    nameMethod(heap, function, key, kind);
    // DefinePropertyOrThrow (ecma262/#sec-definepropertyorthrow) refuses to replace a property that cannot be
    // configured, as a class's prototype property is to its static methods.
    JsProperty found = jsFindOwn(heap, object, key);
    if (found.value != nullptr && (found.flags & JsPropertyFlag_Configurable) == 0)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the property cannot be redefined");
    if (kind == JsPropertyKind_Value) {
        jsDefineOwn(heap, object, key, jsCellValue(function), JsPropertyFlag_Hidden);
        return true;
    }
    JsAccessor* accessor = nullptr;
    if (found.value != nullptr && (found.flags & JsPropertyFlag_Accessor) != 0) {
        accessor = static_cast<JsAccessor*>(jsCellOf(*found.value));
    } else {
        accessor = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
        jsDefineOwn(heap, object, key, jsCellValue(accessor), JsPropertyFlag_Configurable | JsPropertyFlag_Accessor);
    }
    (kind == JsPropertyKind_Getter ? accessor->getter : accessor->setter) = jsCellValue(function);
    jsWriteBarrier(accessor);
    return true;
}

// Reads the property `name` of `base`, as jsGet does, and records in an entry of `cache` where it found the property,
// if a later read can find it there: the receiver is an object with a shape, and the property is a named property of
// the receiver or of an object on its prototype chain, with no proxy, String object or array length on the way. Stores
// a value through a store's cache (JsStoreCache), if the cache holds for the receiver. Returns false if it does not,
// and the store takes the slow way. Stores a value through an entry of a store's cache, if the entry holds for the
// receiver. Returns false if it does not.
PR_FORCE_INLINE bool storeThrough(JsHeap* heap, JsObject* object, const JsStoreCacheEntry& entry, PrJsValue value) {
    if (entry.epoch != heap->cacheEpoch || object->shape != entry.shape || object->objectClass != entry.objectClass)
        return false;
    if (entry.to == entry.shape) {
        jsWriteBarrier(object);
        object->slots[entry.slot] = value;
        return true;
    }
    if (object->proto != entry.proto || !object->extensible || object->cacheWatched)
        return false;
    jsWriteBarrier(object);
    jsObjectPushSlot(object, value);
    object->shape = entry.to;
    return true;
}

// Stores a value through the entries of a store's cache after its first, for a store that meets several layouts.
PR_NOINLINE bool storeCachedPolymorphic(JsHeap* heap, JsObject* object, const JsStoreCache& cache, PrJsValue value) {
    for (uint32_t i = 1; i < kJsPropertyCacheEntries; ++i) {
        if (storeThrough(heap, object, cache.entries[i], value))
            return true;
    }
    return false;
}

// Stores a value through a store's cache (JsStoreCache), if an entry holds for the receiver. Returns false if none
// does, and the store takes the slow way. The first entry, which a store that meets one layout fills, is tried in the
// store's handler, and the others apart from it.
PR_FORCE_INLINE bool storeCached(JsHeap* heap, JsObject* object, const JsStoreCache& cache, PrJsValue value) {
    return storeThrough(heap, object, cache.entries[0], value) || storeCachedPolymorphic(heap, object, cache, value);
}

// The entry of a store's cache that a miss fills: one that is not valid, or else the next in turn.
JsStoreCacheEntry* storeEntry(JsHeap* heap, JsStoreCache* cache) {
    for (JsStoreCacheEntry& entry : cache->entries) {
        if (entry.epoch != heap->cacheEpoch)
            return &entry;
    }
    JsStoreCacheEntry* entry = &cache->entries[cache->next];
    cache->next = (cache->next + 1) % kJsPropertyCacheEntries;
    return entry;
}

// Fills a store's cache after a store by name that took the slow way into an object whose shape was `shape` before it:
// for an object of a class whose stores by name are ordinary, a write of a writable data property that the object has,
// or the addition of one that its shape's transition made. Returns true if adding the property `name` to `object` is
// what OrdinarySet does (ecma262/#sec-ordinarysetwithowndescriptor): its prototypes have no setter of the name, nor a
// proxy or another object whose sets are its own on the way, so the set creates a data property on the receiver. The
// prototypes are watched (JsObject::cacheWatched), so a change to them voids the entry.
bool addsOrdinarily(JsHeap* heap, const JsObject* object, uint32_t name) {
    for (JsObject* proto = object->proto; proto != nullptr; proto = proto->proto) {
        JsObjectClass objectClass = proto->objectClass;
        if (objectClass != JsObjectClass_Plain && objectClass != JsObjectClass_Function &&
                objectClass != JsObjectClass_Array && objectClass != JsObjectClass_Native)
            return false;
        JsProperty found = jsFindOwn(heap, proto, jsKeyName(name));
        if (found.value != nullptr)
            return (found.flags & (JsPropertyFlag_Accessor | JsPropertyFlag_Writable)) == JsPropertyFlag_Writable;
    }
    return true;
}

void fillStoreCache(JsHeap* heap, const JsObject* object, JsShape* PR_NULLABLE shape, uint32_t name, JsStoreCache* cache) {
    JsObjectClass objectClass = object->objectClass;
    if (shape == nullptr || object->shape == nullptr || (objectClass != JsObjectClass_Plain &&
            objectClass != JsObjectClass_Function && objectClass != JsObjectClass_Array))
        return;
    const JsShape* now = object->shape;
    JsPropertyFlags data = JsPropertyFlag_Default;
    if (now == shape) {
        JsProperty found = jsFindOwn(heap, const_cast<JsObject*>(object), jsKeyName(name));
        // A property that the object's class keeps elsewhere, as an array's length, is no slot's.
        if (found.value == nullptr || found.value < object->slots || found.value >= object->slots + object->slotCount ||
                (found.flags & (JsPropertyFlag_Accessor | JsPropertyFlag_Writable)) != JsPropertyFlag_Writable)
            return;
        *storeEntry(heap, cache) = {
            .epoch = heap->cacheEpoch,
            .shape = shape,
            .to = shape,
            .proto = object->proto,
            .slot = uint32_t(found.value - object->slots),
            .objectClass = objectClass,
        };
    } else if (now->parent == shape && now->name == name && now->flags == data && !object->cacheWatched &&
            addsOrdinarily(heap, object, name)) {
        *storeEntry(heap, cache) = {
            .epoch = heap->cacheEpoch,
            .shape = shape,
            .to = object->shape,
            .proto = object->proto,
            .slot = now->slot,
            .objectClass = objectClass,
        };
    }
}

bool getCached(JsRealm* realm, PrJsValue base, uint32_t name, JsPropertyCache* cache, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    JsKey key = jsKeyOf(heap, jsNameString(heap, name));
    JsObject* receiver = jsObjectOf(base);
    if (receiver == nullptr || key.isIndex || receiver->shape == nullptr)
        return jsGet(realm, base, key, out);
    for (JsObject* o = receiver; o != nullptr; o = o->proto) {
        double number = 0;
        if (o->objectClass == JsObjectClass_Proxy || o->objectClass == JsObjectClass_Forwarding ||
                o->objectClass == JsObjectClass_String || o->objectClass == JsObjectClass_NamedProperties ||
                isArrayLength(heap, o, key) || typedArrayKey(heap, o, key, &number) || hostNames(o, key))
            return jsGet(realm, base, key, out);
        JsProperty found = jsFindOwn(heap, o, key);
        if (found.value == nullptr)
            continue;
        uint32_t at = cache->next;
        for (uint32_t i = 0; i < kJsPropertyCacheEntries; ++i) {
            if (cache->entries[i].epoch != heap->cacheEpoch) {
                at = i;
                break;
            }
        }
        if (at == cache->next)
            cache->next = (cache->next + 1) % kJsPropertyCacheEntries;
        cache->entries[at] = {
            .epoch = heap->cacheEpoch,
            .shape = receiver->shape,
            .proto = receiver->proto,
            .holder = o != receiver ? o : nullptr,
            .value = found.value,
            .slot = o == receiver ? uint32_t(found.value - receiver->slots) : 0,
            .flags = found.flags,
            .objectClass = receiver->objectClass,
        };
        return readFound(realm, o, found, base, key, out);
    }
    *out = kJsUndefined;
    return true;
}

// Reads the global binding `name`: a lexical declaration of the realm's scripts, or a property of the global object.
// Throws a ReferenceError for a name with neither, or for a lexical declaration before its initialization, unless
// `typeOf` is true, in which case a missing name is undefined. Fills `cache` with where it found the binding, unless a
// proxy is on the global object's prototype chain.
bool getGlobalCached(JsRealm* realm, uint32_t name, bool typeOf, JsGlobalCache* cache, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    JsKey key = jsKeyName(name);
    PrJsValue* lexical = jsFindOwn(heap, realm->lexicals, key).value;
    if (lexical != nullptr) {
        *cache = {.epoch = heap->cacheEpoch, .value = lexical, .lexical = true};
        if (jsIsHole(*lexical))
            return throwNamed(realm, PrJsErrorKind_ReferenceError, name, " is not initialized");
        *out = *lexical;
        return true;
    }
    for (JsObject* o = realm->global; o != nullptr; o = o->proto) {
        if (o->objectClass == JsObjectClass_Proxy || o->objectClass == JsObjectClass_Forwarding ||
                o->objectClass == JsObjectClass_NamedProperties)
            break;
        JsProperty found = jsFindOwn(heap, o, key);
        if (found.value == nullptr)
            continue;
        *cache = {.epoch = heap->cacheEpoch, .holder = o, .value = found.value, .flags = found.flags};
        return readFound(realm, o, found, jsCellValue(realm->global), key, out);
    }
    bool has = false;
    if (!jsHasProperty(realm, realm->global, key, &has))
        return false;
    if (has)
        return jsGet(realm, jsCellValue(realm->global), key, out);
    if (!typeOf)
        return throwNamed(realm, PrJsErrorKind_ReferenceError, name, " is not defined");
    *out = kJsUndefined;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// The interpreter
//
// Each op has a handler, which runs it and then tail-calls the handler of the next op, the structure of lib/wasm's
// interpreter. Where the compiler does not guarantee tail calls, a handler returns the next op to a loop instead.

// 1 if each handler tail-calls the next op's, and 0 if a loop calls each one in turn.
#if defined(PR_MUSTTAIL)
#define JS_TAIL_CALLS 1
#else
#define JS_TAIL_CALLS 0
#endif

#define JS_HANDLER(name)                                                                                     \
    const JsInstruction* PR_NULLABLE PR_PRESERVE_NONE op##name(const JsInstruction* ip, PrJsValue* r,      \
        JsEnvironment* PR_NULLABLE environment, JsHeap* heap, JsExecution* execution)

// The names that an instruction's steps use: the execution's state, the instruction's index `start`, the instruction
// that runs next, and `ok`, which a step clears when it throws. A handler that declares them so records no instruction,
// and records it (JS_RECORD) before any step that may call into script or throw, which its common case does not.
#define JS_LOCALS_UNRECORDED()                                      \
    JsFrame* frame = execution->frame;                                \
    PrJsValue* out = execution->out;                                \
    JsRealm* realm = execution->realm;                              \
    JsCode* code = execution->code;                                 \
    uint32_t mark = execution->mark;                                \
    bool strict = execution->strict;                                \
    uint32_t start = uint32_t(ip - code->instructions.data);        \
    const JsInstruction* next = ip + 1;                             \
    bool ok = true;                                                 \
    (void)frame;                                                    \
    (void)out;                                                      \
    (void)realm;                                                    \
    (void)mark;                                                     \
    (void)strict;                                                   \
    (void)start;                                                    \
    (void)next;                                                     \
    (void)environment;                                              \
    (void)heap;                                                     \
    (void)r;                                                        \
    (void)ok

// The execution records the instruction (JS_RECORD), where a stack trace finds it, for an error that the instruction
// makes or for any call into script that it makes, explicit or not, as a getter's.
#define JS_RECORD() execution->at = ip

// The names that an instruction's steps use (JS_LOCALS_UNRECORDED), for an instruction that it records at once.
#define JS_LOCALS()            \
    JS_LOCALS_UNRECORDED();    \
    JS_RECORD()

// Continues at the instruction `at`, of the execution `to` over `registers` in `scope`: the current execution's, or a
// call's or its caller's once it returns.
#if JS_TAIL_CALLS
#define JS_CONTINUE(at, registers, scope, to)                                         \
    do {                                                                              \
        const JsInstruction* next_ = (at);                                            \
        PR_MUSTTAIL return next_->handler(next_, (registers), (scope), heap, (to));   \
    } while (0)

#else
#define JS_CONTINUE(at, registers_, scope_, to_)     \
    do {                                             \
        JsExecution* root_ = execution->root;        \
        root_->current = (to_);                      \
        root_->registers = (registers_);             \
        root_->environment = (scope_);               \
        return (at);                                 \
    } while (0)

#endif

// Continues at the instruction `at` of the current execution.
#define JS_DISPATCH(at) JS_CONTINUE((at), r, environment, execution)

// Raises the exception that the instruction at `ip` threw: continues at the raise instruction, which finds the try
// block that takes it. A handler continues only by a tail call or by returning the next instruction, and never calls
// another handler: a handler's frame may keep its base in a register that the handlers do not preserve.
#define JS_RAISE()                   \
    do {                             \
        execution->raising = ip;     \
        JS_DISPATCH(&kJsRaise);      \
    } while (0)

// Ends an instruction: continues at `next`, or raises the exception that the instruction threw.
#define JS_DONE()              \
    do {                       \
        if (ok)                \
            JS_DISPATCH(next); \
        JS_RAISE();            \
    } while (0)

// Ends the execution, which succeeded if `result` is true.
#define JS_EXIT(result)               \
    do {                              \
        execution->ok = (result);     \
        return nullptr;               \
    } while (0)

// The handlers, which the table names before they are defined. A handler that serves several ops is a template of the
// op that it runs.
JS_HANDLER(Raise);
JS_HANDLER(Load);
JS_HANDLER(LoadUndefined);
JS_HANDLER(LoadNull);
JS_HANDLER(DisposeCapability);
JS_HANDLER(AddDisposable);
JS_HANDLER(Dispose);
JS_HANDLER(DisposeBegin);
JS_HANDLER(DisposeStep);
JS_HANDLER(DisposeAwaited);
JS_HANDLER(DisposeEnd);
JS_HANDLER(GlobalThis);
JS_HANDLER(LoadTrue);
JS_HANDLER(LoadFalse);
JS_HANDLER(LoadHole);
JS_HANDLER(Move);
JS_HANDLER(CheckHole);
JS_HANDLER(GetEnv);
JS_HANDLER(SetEnv);
JS_HANDLER(PushEnv);
JS_HANDLER(PopEnv);
JS_HANDLER(CopyEnv);
JS_HANDLER(SaveEnv);
JS_HANDLER(RestoreEnv);
template <JsOp kOp>
JS_HANDLER(GetGlobal);
JS_HANDLER(SetGlobal);
JS_HANDLER(DeclareGlobal);
JS_HANDLER(DeleteGlobal);
JS_HANDLER(HasGlobal);
JS_HANDLER(HasProperty);
JS_HANDLER(GetProp);
JS_HANDLER(SetProp);
JS_HANDLER(GetElem);
JS_HANDLER(SetElem);
template <JsOp kOp>
JS_HANDLER(DeleteProp);
JS_HANDLER(In);
JS_HANDLER(InstanceOf);
JS_HANDLER(Add);
template <JsOp kOp>
JS_HANDLER(Sub);
template <JsOp kOp>
JS_HANDLER(Shl);
template <JsOp kOp>
JS_HANDLER(Eq);
template <JsOp kOp>
JS_HANDLER(StrictEq);
template <JsOp kOp>
JS_HANDLER(Lt);
template <JsOp kOp>
JS_HANDLER(Neg);
JS_HANDLER(Not);
JS_HANDLER(Typeof);
JS_HANDLER(ToString);
JS_HANDLER(Jump);
JS_HANDLER(JumpIfTrue);
JS_HANDLER(JumpIfFalse);
JS_HANDLER(JumpIfNullish);
template <JsOp kOp, bool kWhen>
JS_HANDLER(JumpOn);
JS_HANDLER(NewObject);
JS_HANDLER(NewArray);
JS_HANDLER(NewRegExp);
JS_HANDLER(ArrayPush);
JS_HANDLER(ArrayHole);
JS_HANDLER(ArraySpread);
JS_HANDLER(CopyDataProperties);
JS_HANDLER(RequireObjectCoercible);
template <JsOp kOp>
JS_HANDLER(DefineField);
JS_HANDLER(DefineNamedField);
JS_HANDLER(SetLiteralProto);
JS_HANDLER(Closure);
JS_HANDLER(Call);
JS_HANDLER(New);
JS_HANDLER(CallEval);
JS_HANDLER(Return);
JS_HANDLER(DerivedReturn);
JS_HANDLER(NewClass);
JS_HANDLER(DefineMethod);
JS_HANDLER(AddField);
JS_HANDLER(AddPrivateMethod);
JS_HANDLER(DefinePrivateMethod);
JS_HANDLER(DefineOwnField);
JS_HANDLER(NewPrivateName);
JS_HANDLER(GetPrivate);
JS_HANDLER(SetPrivate);
JS_HANDLER(HasPrivate);
JS_HANDLER(SetHome);
JS_HANDLER(SetFunctionName);
JS_HANDLER(ToKey);
JS_HANDLER(SuperCall);
JS_HANDLER(InitThis);
JS_HANDLER(InitFields);
JS_HANDLER(SuperBase);
JS_HANDLER(SuperGet);
JS_HANDLER(SuperSet);
JS_HANDLER(ThrowSuperDelete);
JS_HANDLER(Throw);
JS_HANDLER(ThrowConst);
JS_HANDLER(ForInStart);
JS_HANDLER(ForInNext);
JS_HANDLER(GetIterator);
JS_HANDLER(IteratorStep);
JS_HANDLER(IteratorClose);
JS_HANDLER(InitialYield);
JS_HANDLER(Yield);
JS_HANDLER(AsyncStart);
JS_HANDLER(Await);
JS_HANDLER(DelegateStep);
JS_HANDLER(IteratorCloseQuiet);
JS_HANDLER(RequireObject);
JS_HANDLER(ThrowError);
JS_HANDLER(GetImport);
JS_HANDLER(ImportMeta);
JS_HANDLER(ImportCall);
JS_HANDLER(Arguments);
JS_HANDLER(Rest);
JS_HANDLER(Safepoint);
JS_HANDLER(Invalid);

// The instructions of a call (JsOp_Call): its own, and the one that holds its last operand.
constexpr uint32_t kJsCallWidth = 2;

// The registers that a call makes undefined at a time, whose bits are zero: a call's registers are cleared in whole
// blocks, past its last register into the stack's room above it, so that most calls clear theirs with a few stores in
// place rather than a call of memset.
constexpr uint32_t kJsRegisterBlock = 4;

PR_FORCE_INLINE void clearRegisters(PrJsValue* registers, uint32_t count) {
    static_assert(kJsUndefinedBits == 0);
    constexpr size_t block = kJsRegisterBlock * sizeof(PrJsValue);
    switch ((count + kJsRegisterBlock - 1) / kJsRegisterBlock) {
        case 0:
            return;
        case 1:
            prMemZero(registers, block);
            return;
        case 2:
            prMemZero(registers, 2 * block);
            return;
        case 3:
            prMemZero(registers, 3 * block);
            return;
        case 4:
            prMemZero(registers, 4 * block);
            return;
        case 5:
            prMemZero(registers, 5 * block);
            return;
        case 6:
            prMemZero(registers, 6 * block);
            return;
        default:
            prMemZero(registers, size_t(count) * sizeof(PrJsValue));
            return;
    }
}

void leaveCall(JsHeap* heap, JsActivation* activation);

// Begins a call of the script function `function` that runs in its caller's chain of handlers: an activation, with the
// callee's registers and execution. The callee's result goes to `result`, and the caller continues at `returnIp` over
// `callerRegisters` in `callerEnvironment`. Returns the callee's execution, or null with an exception pending if the
// call cannot begin: past the most activations or registers, or with a receiver that a sloppy function's this cannot
// take.
JsExecution* PR_NULLABLE enterCall(JsRealm* realm, JsExecution* caller, PrJsValue* callerRegisters,
        JsEnvironment* PR_NULLABLE callerEnvironment, const JsInstruction* returnIp, PrJsValue* result,
        JsFunctionObject* function, PrJsValue receiver, const PrJsValue* PR_NULLABLE args, uint32_t argc) {
    JsHeap* heap = realm->heap;
    JsRealm* calleeRealm = function->realm != nullptr ? function->realm : realm;
    JsCode* code = function->code;
    if (heap->activationCount == kJsMaxActivations || !heap->stack.room(code->registerCount + kJsRegisterBlock)) {
        jsThrow(calleeRealm, PrJsErrorKind_RangeError, "Maximum call stack size exceeded");
        return nullptr;
    }
    PrJsValue thisArgument = receiver;
    if ((code->flags & (JsCodeFlag_Strict | JsCodeFlag_Arrow)) == 0 &&
            !sloppyThis(calleeRealm, receiver, &thisArgument))
        return nullptr;
    if (heap->activations == nullptr)
        heap->activations = static_cast<JsActivation*>(prMemoryAlloc(kJsMaxActivations * sizeof(JsActivation)));
    JsActivation* activation = &heap->activations[heap->activationCount++];
    uint32_t base = heap->stack.count;
    heap->stack.count += code->registerCount;
    PrJsValue* r = heap->stack.data + base;
    clearRegisters(r, code->registerCount);
    r[kJsRegisterThis] = thisArgument;
    r[kJsRegisterCallee] = jsCellValue(function);
    r[kJsRegisterNewTarget] = kJsUndefined;
    for (uint32_t i = 0; i < code->paramCount && i < argc; ++i)
        r[kJsRegisterFirstParameter + i] = args[i];
    activation->frame = {
        .realm = calleeRealm,
        .code = code,
        .callee = function,
        .environment = function->environment,
        .base = base,
        .args = args,
        .argc = argc,
    };
    activation->execution = {
        .frame = &activation->frame,
        .out = result,
        .realm = calleeRealm,
        .code = code,
        .mark = heap->scope.count,
        .strict = (code->flags & JsCodeFlag_Strict) != 0,
        .activation = activation,
        .root = caller->root,
    };
    activation->returnIp = returnIp;
    activation->callerRegisters = callerRegisters;
    activation->callerEnvironment = callerEnvironment;
    activation->caller = caller;
    heap->scriptRealm = calleeRealm;
    jsMaybeCollect(heap);
    if (!jsCheckInterrupt(calleeRealm)) {
        leaveCall(heap, activation);
        return nullptr;
    }
    return &activation->execution;
}

// Ends the call that an activation runs: its registers and its place in the stack of activations.
void leaveCall(JsHeap* heap, JsActivation* activation) {
    PR_ASSERT(activation == &heap->activations[heap->activationCount - 1]);
    heap->stack.count = activation->frame.base;
    heap->scriptRealm = activation->caller->realm;
    --heap->activationCount;
}

// The instruction that handles an exception (JS_RAISE).
constexpr JsInstruction kJsRaise = {.handler = opRaise};

// The handler of each op, by JsOp. An op without a handler is not one that the compiler emits.
struct JsHandlerTable {
    JsOpHandler handlers[JsOp_Count + 1];
};

constexpr JsHandlerTable makeHandlers() {
    JsHandlerTable table = {};
    for (JsOpHandler& handler : table.handlers)
        handler = opInvalid;
    table.handlers[JsOp_Load] = opLoad;
    table.handlers[JsOp_LoadUndefined] = opLoadUndefined;
    table.handlers[JsOp_LoadNull] = opLoadNull;
    table.handlers[JsOp_DisposeCapability] = opDisposeCapability;
    table.handlers[JsOp_AddDisposable] = opAddDisposable;
    table.handlers[JsOp_Dispose] = opDispose;
    table.handlers[JsOp_DisposeBegin] = opDisposeBegin;
    table.handlers[JsOp_DisposeStep] = opDisposeStep;
    table.handlers[JsOp_DisposeAwaited] = opDisposeAwaited;
    table.handlers[JsOp_DisposeEnd] = opDisposeEnd;
    table.handlers[JsOp_GlobalThis] = opGlobalThis;
    table.handlers[JsOp_LoadTrue] = opLoadTrue;
    table.handlers[JsOp_LoadFalse] = opLoadFalse;
    table.handlers[JsOp_LoadHole] = opLoadHole;
    table.handlers[JsOp_Move] = opMove;
    table.handlers[JsOp_CheckHole] = opCheckHole;
    table.handlers[JsOp_GetEnv] = opGetEnv;
    table.handlers[JsOp_SetEnv] = opSetEnv;
    table.handlers[JsOp_PushEnv] = opPushEnv;
    table.handlers[JsOp_PopEnv] = opPopEnv;
    table.handlers[JsOp_CopyEnv] = opCopyEnv;
    table.handlers[JsOp_SaveEnv] = opSaveEnv;
    table.handlers[JsOp_RestoreEnv] = opRestoreEnv;
    table.handlers[JsOp_GetGlobal] = opGetGlobal<JsOp_GetGlobal>;
    table.handlers[JsOp_TypeofGlobal] = opGetGlobal<JsOp_TypeofGlobal>;
    table.handlers[JsOp_SetGlobal] = opSetGlobal;
    table.handlers[JsOp_DeclareGlobal] = opDeclareGlobal;
    table.handlers[JsOp_DeleteGlobal] = opDeleteGlobal;
    table.handlers[JsOp_HasGlobal] = opHasGlobal;
    table.handlers[JsOp_HasProperty] = opHasProperty;
    table.handlers[JsOp_GetProp] = opGetProp;
    table.handlers[JsOp_SetProp] = opSetProp;
    table.handlers[JsOp_GetElem] = opGetElem;
    table.handlers[JsOp_SetElem] = opSetElem;
    table.handlers[JsOp_DeleteProp] = opDeleteProp<JsOp_DeleteProp>;
    table.handlers[JsOp_DeleteElem] = opDeleteProp<JsOp_DeleteElem>;
    table.handlers[JsOp_In] = opIn;
    table.handlers[JsOp_InstanceOf] = opInstanceOf;
    table.handlers[JsOp_Add] = opAdd;
    table.handlers[JsOp_Sub] = opSub<JsOp_Sub>;
    table.handlers[JsOp_Mul] = opSub<JsOp_Mul>;
    table.handlers[JsOp_Div] = opSub<JsOp_Div>;
    table.handlers[JsOp_Mod] = opSub<JsOp_Mod>;
    table.handlers[JsOp_Exp] = opSub<JsOp_Exp>;
    table.handlers[JsOp_Shl] = opSub<JsOp_Shl>;
    table.handlers[JsOp_Shr] = opSub<JsOp_Shr>;
    table.handlers[JsOp_Ushr] = opSub<JsOp_Ushr>;
    table.handlers[JsOp_BitAnd] = opSub<JsOp_BitAnd>;
    table.handlers[JsOp_BitOr] = opSub<JsOp_BitOr>;
    table.handlers[JsOp_BitXor] = opSub<JsOp_BitXor>;
    table.handlers[JsOp_Eq] = opEq<JsOp_Eq>;
    table.handlers[JsOp_Ne] = opEq<JsOp_Ne>;
    table.handlers[JsOp_StrictEq] = opStrictEq<JsOp_StrictEq>;
    table.handlers[JsOp_StrictNe] = opStrictEq<JsOp_StrictNe>;
    table.handlers[JsOp_Lt] = opLt<JsOp_Lt>;
    table.handlers[JsOp_Le] = opLt<JsOp_Le>;
    table.handlers[JsOp_Gt] = opLt<JsOp_Gt>;
    table.handlers[JsOp_Ge] = opLt<JsOp_Ge>;
    table.handlers[JsOp_Neg] = opNeg<JsOp_Neg>;
    table.handlers[JsOp_ToNumeric] = opNeg<JsOp_ToNumeric>;
    table.handlers[JsOp_ToNumber] = opNeg<JsOp_ToNumber>;
    table.handlers[JsOp_BitNot] = opNeg<JsOp_BitNot>;
    table.handlers[JsOp_Inc] = opNeg<JsOp_Inc>;
    table.handlers[JsOp_Dec] = opNeg<JsOp_Dec>;
    table.handlers[JsOp_Not] = opNot;
    table.handlers[JsOp_Typeof] = opTypeof;
    table.handlers[JsOp_ToString] = opToString;
    table.handlers[JsOp_Jump] = opJump;
    table.handlers[JsOp_JumpIfTrue] = opJumpIfTrue;
    table.handlers[JsOp_JumpIfFalse] = opJumpIfFalse;
    table.handlers[JsOp_JumpIfNullish] = opJumpIfNullish;
    table.handlers[JsOp_JumpUnlessStrictEq] = opJumpOn<JsOp_StrictEq, false>;
    table.handlers[JsOp_JumpUnlessStrictNe] = opJumpOn<JsOp_StrictNe, false>;
    table.handlers[JsOp_JumpUnlessLt] = opJumpOn<JsOp_Lt, false>;
    table.handlers[JsOp_JumpUnlessLe] = opJumpOn<JsOp_Le, false>;
    table.handlers[JsOp_JumpUnlessGt] = opJumpOn<JsOp_Gt, false>;
    table.handlers[JsOp_JumpUnlessGe] = opJumpOn<JsOp_Ge, false>;
    table.handlers[JsOp_JumpIfStrictEq] = opJumpOn<JsOp_StrictEq, true>;
    table.handlers[JsOp_JumpIfStrictNe] = opJumpOn<JsOp_StrictNe, true>;
    table.handlers[JsOp_JumpIfLt] = opJumpOn<JsOp_Lt, true>;
    table.handlers[JsOp_JumpIfLe] = opJumpOn<JsOp_Le, true>;
    table.handlers[JsOp_JumpIfGt] = opJumpOn<JsOp_Gt, true>;
    table.handlers[JsOp_JumpIfGe] = opJumpOn<JsOp_Ge, true>;
    table.handlers[JsOp_NewObject] = opNewObject;
    table.handlers[JsOp_NewArray] = opNewArray;
    table.handlers[JsOp_NewRegExp] = opNewRegExp;
    table.handlers[JsOp_ArrayPush] = opArrayPush;
    table.handlers[JsOp_ArrayHole] = opArrayHole;
    table.handlers[JsOp_ArraySpread] = opArraySpread;
    table.handlers[JsOp_CopyDataProperties] = opCopyDataProperties;
    table.handlers[JsOp_RequireObjectCoercible] = opRequireObjectCoercible;
    table.handlers[JsOp_DefineField] = opDefineField<JsOp_DefineField>;
    table.handlers[JsOp_DefineNamedField] = opDefineNamedField;
    table.handlers[JsOp_SetLiteralProto] = opSetLiteralProto;
    table.handlers[JsOp_DefineGetter] = opDefineField<JsOp_DefineGetter>;
    table.handlers[JsOp_DefineSetter] = opDefineField<JsOp_DefineSetter>;
    table.handlers[JsOp_Closure] = opClosure;
    table.handlers[JsOp_Call] = opCall;
    table.handlers[JsOp_New] = opNew;
    table.handlers[JsOp_CallEval] = opCallEval;
    table.handlers[JsOp_Return] = opReturn;
    table.handlers[JsOp_DerivedReturn] = opDerivedReturn;
    table.handlers[JsOp_NewClass] = opNewClass;
    table.handlers[JsOp_DefineMethod] = opDefineMethod;
    table.handlers[JsOp_AddField] = opAddField;
    table.handlers[JsOp_AddPrivateMethod] = opAddPrivateMethod;
    table.handlers[JsOp_DefinePrivateMethod] = opDefinePrivateMethod;
    table.handlers[JsOp_DefineOwnField] = opDefineOwnField;
    table.handlers[JsOp_NewPrivateName] = opNewPrivateName;
    table.handlers[JsOp_GetPrivate] = opGetPrivate;
    table.handlers[JsOp_SetPrivate] = opSetPrivate;
    table.handlers[JsOp_HasPrivate] = opHasPrivate;
    table.handlers[JsOp_SetHome] = opSetHome;
    table.handlers[JsOp_SetFunctionName] = opSetFunctionName;
    table.handlers[JsOp_ToKey] = opToKey;
    table.handlers[JsOp_SuperCall] = opSuperCall;
    table.handlers[JsOp_InitThis] = opInitThis;
    table.handlers[JsOp_InitFields] = opInitFields;
    table.handlers[JsOp_SuperGet] = opSuperGet;
    table.handlers[JsOp_SuperSet] = opSuperSet;
    table.handlers[JsOp_ThrowSuperDelete] = opThrowSuperDelete;
    table.handlers[JsOp_SuperBase] = opSuperBase;
    table.handlers[JsOp_Throw] = opThrow;
    table.handlers[JsOp_ThrowConst] = opThrowConst;
    table.handlers[JsOp_ForInStart] = opForInStart;
    table.handlers[JsOp_ForInNext] = opForInNext;
    table.handlers[JsOp_GetIterator] = opGetIterator;
    table.handlers[JsOp_IteratorStep] = opIteratorStep;
    table.handlers[JsOp_IteratorClose] = opIteratorClose;
    table.handlers[JsOp_InitialYield] = opInitialYield;
    table.handlers[JsOp_Yield] = opYield;
    table.handlers[JsOp_AsyncStart] = opAsyncStart;
    table.handlers[JsOp_Await] = opAwait;
    table.handlers[JsOp_DelegateStep] = opDelegateStep;
    table.handlers[JsOp_IteratorCloseQuiet] = opIteratorCloseQuiet;
    table.handlers[JsOp_RequireObject] = opRequireObject;
    table.handlers[JsOp_ThrowError] = opThrowError;
    table.handlers[JsOp_GetImport] = opGetImport;
    table.handlers[JsOp_ImportMeta] = opImportMeta;
    table.handlers[JsOp_ImportCall] = opImportCall;
    table.handlers[JsOp_Arguments] = opArguments;
    table.handlers[JsOp_Rest] = opRest;
    table.handlers[JsOp_Safepoint] = opSafepoint;
    return table;
}

constexpr JsHandlerTable kJsHandlers = makeHandlers();

JS_HANDLER(Load) {
    JS_LOCALS_UNRECORDED();
    r[ip->a] = code->constants.data[ip->b];
    JS_DONE();
}

JS_HANDLER(LoadUndefined) {
    JS_LOCALS_UNRECORDED();
    r[ip->a] = kJsUndefined;
    JS_DONE();
}

JS_HANDLER(LoadNull) {
    JS_LOCALS_UNRECORDED();
    r[ip->a] = kJsNull;
    JS_DONE();
}

// The resources of a scope with using declarations (js_dispose.h).

JsInternalObject* capabilityIn(PrJsValue value) {
    return jsAs<JsInternalObject>(jsObjectOf(value));
}

JS_HANDLER(DisposeCapability) {
    JS_LOCALS();
    r[ip->a] = jsCellValue(jsDisposeCapabilityCreate(heap));
    JS_DONE();
}

JS_HANDLER(AddDisposable) {
    JS_LOCALS();
    ok = jsAddDisposableResource(realm, capabilityIn(r[ip->a]), r[ip->b], JsDisposeHint(ip->c));
    JS_DONE();
}

JS_HANDLER(Dispose) {
    JS_LOCALS();
    JsInternalObject* capability = capabilityIn(r[ip->a]);
    jsDisposeBegin(capability, ip->c != 0, r[ip->b]);
    bool awaits = false;
    PrJsValue awaited = kJsUndefined;
    ok = jsDisposeStep(realm, capability, &awaits, &awaited);
    PR_ASSERT(!ok || !awaits);
    if (ok) {
        bool thrown = false;
        PrJsValue error = kJsUndefined;
        jsDisposeEnd(capability, &thrown, &error);
        if (thrown)
            ok = jsThrowValue(heap, error);
    }
    JS_DONE();
}

JS_HANDLER(DisposeBegin) {
    JS_LOCALS();
    jsDisposeBegin(capabilityIn(r[ip->a]), ip->c != 0, r[ip->b]);
    JS_DONE();
}

JS_HANDLER(DisposeStep) {
    JS_LOCALS();
    bool awaits = false;
    PrJsValue awaited = kJsUndefined;
    ok = jsDisposeStep(realm, capabilityIn(r[ip->b]), &awaits, &awaited);
    r[ip->a] = jsBool(awaits);
    r[ip->c] = awaited;
    JS_DONE();
}

JS_HANDLER(DisposeAwaited) {
    JS_LOCALS();
    jsDisposeAwaited(realm, capabilityIn(r[ip->a]), ip->c != 0, r[ip->b]);
    JS_DONE();
}

JS_HANDLER(DisposeEnd) {
    JS_LOCALS();
    bool thrown = false;
    PrJsValue error = kJsUndefined;
    jsDisposeEnd(capabilityIn(r[ip->a]), &thrown, &error);
    if (thrown)
        ok = jsThrowValue(heap, error);
    JS_DONE();
}

JS_HANDLER(GlobalThis) {
    JS_LOCALS();
    r[ip->a] = jsCellValue(realm->globalThisValue());
    JS_DONE();
}

JS_HANDLER(LoadTrue) {
    JS_LOCALS_UNRECORDED();
    r[ip->a] = jsBool(true);
    JS_DONE();
}

JS_HANDLER(LoadFalse) {
    JS_LOCALS_UNRECORDED();
    r[ip->a] = jsBool(false);
    JS_DONE();
}

JS_HANDLER(LoadHole) {
    JS_LOCALS();
    r[ip->a] = kJsHole;
    JS_DONE();
}

JS_HANDLER(Move) {
    JS_LOCALS_UNRECORDED();
    r[ip->a] = r[ip->b];
    JS_DONE();
}

JS_HANDLER(CheckHole) {
    JS_LOCALS();
    if (jsIsHole(r[ip->a])) {
        PrRawString text = prRawStringCopy(jsStringView(jsNameString(heap, ip->b)));
        prRawStringAppend(&text, " is not initialized");
        ok = jsThrow(realm, PrJsErrorKind_ReferenceError, prRawStringView(&text));
        prRawStringReset(&text);
    }
    JS_DONE();
}

JS_HANDLER(GetEnv) {
    JS_LOCALS();
    r[ip->a] = environmentAt(environment, ip->b)->variables.data[ip->c];
    JS_DONE();
}

JS_HANDLER(SetEnv) {
    JS_LOCALS();
    JsEnvironment* at = environmentAt(environment, ip->a);
    jsWriteBarrier(at);
    at->variables.data[ip->b] = r[ip->c];
    JS_DONE();
}

JS_HANDLER(PushEnv) {
    JS_LOCALS();
    environment = pushEnvironment(heap, environment, ip->a);
    JS_DONE();
}

JS_HANDLER(PopEnv) {
    JS_LOCALS();
    environment = environment->parent;
    JS_DONE();
}

JS_HANDLER(CopyEnv) {
    JS_LOCALS();
    JsEnvironment* copy = pushEnvironment(heap, environment->parent, environment->variables.count);
    prMemCopy(copy->variables.data, environment->variables.data,
        size_t(environment->variables.count) * sizeof(PrJsValue));
    environment = copy;
    JS_DONE();
}

JS_HANDLER(SaveEnv) {
    JS_LOCALS();
    r[ip->a] = environment != nullptr ? jsCellValue(environment) : kJsUndefined;
    JS_DONE();
}

JS_HANDLER(RestoreEnv) {
    JS_LOCALS();
    environment = static_cast<JsEnvironment*>(jsCellOf(r[ip->a]));
    JS_DONE();
}

template <JsOp kOp>
JS_HANDLER(GetGlobal) {
    JS_LOCALS();
    uint32_t name = ip->b;
    JsGlobalCache& cache = code->globalCaches.data[ip->c];
    if (cache.epoch == heap->cacheEpoch && cache.lexical && !jsIsHole(*cache.value)) {
        r[ip->a] = *cache.value;
    } else if (cache.epoch == heap->cacheEpoch && !cache.lexical && (cache.flags & JsPropertyFlag_Accessor) == 0) {
        r[ip->a] = *cache.value;
    } else if (cache.epoch == heap->cacheEpoch && !cache.lexical) {
        ok = readFound(realm, cache.holder, {cache.value, cache.flags}, jsCellValue(realm->global),
            jsKeyName(name), &r[ip->a]);
    } else {
        ok = getGlobalCached(realm, name, kOp == JsOp_TypeofGlobal, &cache, &r[ip->a]);
    }
    JS_DONE();
}

JS_HANDLER(SetGlobal) {
    JS_LOCALS();
    uint32_t name = ip->a;
    JsKey key = jsKeyName(name);
    uint32_t mode = ip->c;
    JsProperty lexical = jsFindOwn(heap, realm->lexicals, key);
    if (lexical.value != nullptr && mode == JsGlobalSet_BlockFunction)
        JS_DONE();
    if (lexical.value != nullptr) {
        jsWriteBarrier(realm->lexicals);
        if (mode == JsGlobalSet_Initialize)
            *lexical.value = r[ip->b];
        else if (jsIsHole(*lexical.value))
            ok = throwNamed(realm, PrJsErrorKind_ReferenceError, name, " is not initialized");
        else if ((lexical.flags & JsPropertyFlag_Writable) == 0)
            ok = throwNamed(realm, PrJsErrorKind_TypeError, name, " is a constant");
        else
            *lexical.value = r[ip->b];
        JS_DONE();
    }
    if (mode == JsGlobalSet_Function || mode == JsGlobalSet_EvalFunction) {
        // CreateGlobalFunctionBinding (ecma262/#sec-createglobalfunctionbinding): a missing or configurable property
        // becomes a writable, enumerable data property that a script cannot delete, and any other takes the value.
        JsDescriptor existing = {};
        ok = jsGetOwnProperty(realm, realm->global, key, &existing);
        if (ok) {
            JsDescriptor descriptor = {.fields = JsDescriptorField_Value, .value = r[ip->b]};
            if (existing.fields == 0 || existing.configurable) {
                descriptor = {
                    .fields = JsDescriptorFields(JsDescriptorField_Value | JsDescriptorField_Writable |
                        JsDescriptorField_Enumerable | JsDescriptorField_Configurable),
                    .writable = true,
                    .enumerable = true,
                    .configurable = mode == JsGlobalSet_EvalFunction,
                    .value = r[ip->b],
                };
            }
            ok = jsDefinePropertyOrThrow(realm, realm->global, key, descriptor);
        }
        JS_DONE();
    }
    if (mode == JsGlobalSet_Strict) {
        bool has = false;
        ok = jsHasProperty(realm, realm->global, key, &has);
        if (ok && !has)
            ok = throwNamed(realm, PrJsErrorKind_ReferenceError, name, " is not defined");
    }
    if (ok)
        ok = jsSet(realm, jsCellValue(realm->global), key, r[ip->b], mode == JsGlobalSet_Strict);
    JS_DONE();
}

JS_HANDLER(DeclareGlobal) {
    JS_LOCALS();
    uint32_t name = ip->a;
    JsKey key = jsKeyName(name);
    uint32_t kind = ip->b;
    bool define = ip->c != 0;
    bool lexical = jsFindOwn(heap, realm->lexicals, key).value != nullptr;
    bool function = kind == JsGlobalDeclaration_Function || kind == JsGlobalDeclaration_EvalFunction;
    bool deletable = kind == JsGlobalDeclaration_EvalVar || kind == JsGlobalDeclaration_EvalFunction ||
        kind == JsGlobalDeclaration_EvalBlockFunction;
    if (kind == JsGlobalDeclaration_BlockFunction || kind == JsGlobalDeclaration_EvalBlockFunction) {
        // A block's function declares its var only where it may, as CanDeclareGlobalVar
        // (ecma262/#sec-candeclareglobalvar) allows, and otherwise is left without one.
        JsDescriptor existing = {};
        bool extensible = false;
        ok = !define || lexical || (jsGetOwnProperty(realm, realm->global, key, &existing) &&
            jsIsExtensible(realm, realm->global, &extensible));
        if (ok && define && !lexical && existing.fields == 0 && extensible)
            jsDefineOwn(heap, realm->global, key, kJsUndefined, JsPropertyFlag_Writable | JsPropertyFlag_Enumerable |
                (deletable ? JsPropertyFlag_Configurable : JsPropertyFlags(0)));
        JS_DONE();
    }
    if (kind == JsGlobalDeclaration_Var || function || deletable) {
        if (lexical) {
            ok = throwNamed(realm, PrJsErrorKind_SyntaxError, name, " is already declared");
            JS_DONE();
        }
        // CanDeclareGlobalVar (ecma262/#sec-candeclareglobalvar) and CanDeclareGlobalFunction
        // (ecma262/#sec-candeclareglobalfunction): a missing property needs an extensible global object, and a function
        // replaces a property that is configurable, or a writable and enumerable data property.
        JsDescriptor existing = {};
        bool extensible = false;
        ok = jsGetOwnProperty(realm, realm->global, key, &existing) &&
            jsIsExtensible(realm, realm->global, &extensible);
        if (!ok)
            JS_DONE();
        // A missing property starts undefined, as a var's does, and as a function's of a block does until its block
        // runs (ecma262/#sec-globaldeclarationinstantiation, as Annex B changes it).
        if (existing.fields == 0) {
            if (!extensible)
                ok = throwNamed(realm, PrJsErrorKind_TypeError, name, " cannot be declared on the global object");
            else if (define)
                jsDefineOwn(heap, realm->global, key, kJsUndefined, JsPropertyFlag_Writable |
                    JsPropertyFlag_Enumerable | (deletable ? JsPropertyFlag_Configurable : JsPropertyFlags(0)));
        } else if (function && !existing.configurable &&
                !(existing.isData() && existing.writable && existing.enumerable)) {
            ok = throwNamed(realm, PrJsErrorKind_TypeError, name, " cannot be declared on the global object");
        }
        JS_DONE();
    }
    // A script's let or const is in the realm's declarative record, which later scripts share, and in no property of
    // the global object.
    JsProperty global = jsFindOwn(heap, realm->global, key);
    if (lexical || (global.value != nullptr && (global.flags & JsPropertyFlag_Configurable) == 0)) {
        ok = throwNamed(realm, PrJsErrorKind_SyntaxError, name, " is already declared");
        JS_DONE();
    }
    if (define)
        jsDefineOwn(heap, realm->lexicals, key, kJsHole,
            kind == JsGlobalDeclaration_Let ? JsPropertyFlag_Writable : JsPropertyFlags(0));
    JS_DONE();
}

JS_HANDLER(DeleteGlobal) {
    JS_LOCALS();
    JsKey key = jsKeyName(ip->b);
    bool deleted = false;
    if (jsFindOwn(heap, realm->lexicals, key).value == nullptr)
        ok = jsDeleteProperty(realm, realm->global, key, false, &deleted);
    r[ip->a] = jsBool(deleted);
    JS_DONE();
}

JS_HANDLER(HasGlobal) {
    JS_LOCALS();
    JsKey key = jsKeyName(ip->b);
    bool has = jsFindOwn(heap, realm->lexicals, key).value != nullptr;
    if (!has)
        ok = jsHasProperty(realm, realm->global, key, &has);
    r[ip->a] = jsBool(has);
    JS_DONE();
}

JS_HANDLER(HasProperty) {
    JS_LOCALS();
    // A with's object holds a name unless its Symbol.unscopables (ecma262/#sec-symbol.unscopables) hides it.
    JsObject* object = nullptr;
    bool has = false;
    JsKey key = jsKeyOf(heap, jsNameString(heap, ip->c));
    ok = jsToObject(realm, r[ip->b], &object) && jsHasProperty(realm, object, key, &has);
    if (ok && has) {
        PrJsValue unscopables = kJsUndefined;
        ok = jsGet(realm, jsCellValue(object), jsWellKnownKey(heap, JsWellKnown_Unscopables), &unscopables);
        PrJsValue blocked = kJsUndefined;
        if (ok && jsObjectOf(unscopables) != nullptr)
            ok = jsGet(realm, unscopables, key, &blocked);
        has = !jsToBoolean(blocked);
    }
    r[ip->a] = jsBool(has);
    JS_DONE();
}

JS_HANDLER(GetProp) {
    JS_LOCALS();
    JsPropertyCache& cache = code->caches.data[ip->d];
    JsObject* object = jsObjectOf(r[ip->b]);
    const JsPropertyCacheEntry* hit = nullptr;
    for (uint32_t i = 0; object != nullptr && i < kJsPropertyCacheEntries && hit == nullptr; ++i) {
        const JsPropertyCacheEntry& entry = cache.entries[i];
        if (entry.epoch == heap->cacheEpoch && entry.shape == object->shape && entry.proto == object->proto &&
                entry.objectClass == object->objectClass)
            hit = &entry;
    }
    if (hit != nullptr) {
        JsObject* holder = hit->holder != nullptr ? hit->holder : object;
        PrJsValue* value = hit->holder != nullptr ? hit->value : &object->slots[hit->slot];
        if ((hit->flags & JsPropertyFlag_Accessor) == 0)
            r[ip->a] = *value;
        else if (JsNativeObject* getter = hostGetter(*value))
            ok = handleGet(getter, object, &r[ip->a]) || callHostGetter(realm, getter, r[ip->b], &r[ip->a]);
        else
            ok = readFound(realm, holder, {value, hit->flags}, r[ip->b], jsKeyName(ip->c), &r[ip->a]);
    } else {
        ok = getCached(realm, r[ip->b], ip->c, &cache, &r[ip->a]);
    }
    JS_DONE();
}

JS_HANDLER(SetProp) {
    JS_LOCALS();
    JsObject* object = jsObjectOf(r[ip->a]);
    JsStoreCache& cache = code->storeCaches.data[ip->d];
    if (object != nullptr && storeCached(heap, object, cache, r[ip->c]))
        JS_DONE();
    JsShape* shape = object != nullptr ? object->shape : nullptr;
    ok = jsSet(realm, r[ip->a], jsKeyName(ip->b), r[ip->c], strict);
    if (ok && object != nullptr)
        fillStoreCache(heap, object, shape, ip->b, &cache);
    JS_DONE();
}

// The object is a literal's, whose prototype script cannot have watched or made a cycle with yet.
JS_HANDLER(SetLiteralProto) {
    JS_LOCALS();
    PrJsValue proto = r[ip->b];
    if (jsIsNull(proto) || jsObjectOf(proto) != nullptr)
        jsObjectSetProto(heap, jsObjectOf(r[ip->a]), jsObjectOf(proto));
    JS_DONE();
}

JS_HANDLER(DefineNamedField) {
    JS_LOCALS();
    JsObject* object = jsObjectOf(r[ip->a]);
    JsStoreCache& cache = code->storeCaches.data[ip->d];
    if (storeCached(heap, object, cache, r[ip->c]))
        JS_DONE();
    JsShape* shape = object->shape;
    jsDefineOwn(heap, object, jsKeyName(ip->b), r[ip->c], JsPropertyFlag_Default);
    fillStoreCache(heap, object, shape, ip->b, &cache);
    JS_DONE();
}

JS_HANDLER(GetElem) {
    JS_LOCALS_UNRECORDED();
    JsKey key = {};
    PrJsValue keyValue = r[ip->c];
    uint32_t index = 0;
    bool indexed = indexOf(keyValue, &index);
    if (indexed && readElement(r[ip->b], index, &r[ip->a]))
        JS_DONE();
    JS_RECORD();
    if (indexed) {
        key = jsKeyIndex(index);
    } else {
        if (jsIsNullish(r[ip->b])) {
            ok = jsThrow(realm, PrJsErrorKind_TypeError, "cannot read a property of undefined or null");
            JS_DONE();
        }
        ok = jsToPropertyKey(realm, keyValue, &key);
    }
    if (ok)
        ok = jsGet(realm, r[ip->b], key, &r[ip->a]);
    JS_DONE();
}

JS_HANDLER(SetElem) {
    JS_LOCALS_UNRECORDED();
    JsKey key = {};
    uint32_t index = 0;
    bool indexed = indexOf(r[ip->b], &index);
    // An array's element is written in place, which neither calls into script nor throws.
    JsObject* object = indexed ? jsObjectOf(r[ip->a]) : nullptr;
    if (object != nullptr && object->objectClass == JsObjectClass_Array && jsArrayWriteElement(object, index, r[ip->c]))
        JS_DONE();
    JS_RECORD();
    if (indexed && writeElement(realm, r[ip->a], index, r[ip->c], &ok))
        JS_DONE();
    if (jsIsNullish(r[ip->a])) {
        ok = jsThrow(realm, PrJsErrorKind_TypeError, "cannot set a property of undefined or null");
        JS_DONE();
    }
    ok = jsToPropertyKey(realm, r[ip->b], &key) && jsSet(realm, r[ip->a], key, r[ip->c], strict);
    JS_DONE();
}

template <JsOp kOp>
JS_HANDLER(DeleteProp) {
    JS_LOCALS();
    bool byName = kOp == JsOp_DeleteProp;
    JsObject* object = nullptr;
    JsKey key = {};
    bool deleted = false;
    ok = jsToObject(realm, r[ip->b], &object);
    if (ok && byName)
        key = jsKeyOf(heap, jsNameString(heap, ip->c));
    else if (ok)
        ok = jsToPropertyKey(realm, r[ip->c], &key);
    if (ok)
        ok = jsDeleteProperty(realm, object, key, strict, &deleted);
    r[ip->a] = jsBool(deleted);
    JS_DONE();
}

JS_HANDLER(In) {
    JS_LOCALS();
    JsObject* object = jsObjectOf(r[ip->c]);
    if (object == nullptr) {
        ok = jsThrow(realm, PrJsErrorKind_TypeError, "the right side of in is not an object");
    } else {
        JsKey key = {};
        bool has = false;
        ok = jsToPropertyKey(realm, r[ip->b], &key) && jsHasProperty(realm, object, key, &has);
        r[ip->a] = jsBool(has);
    }
    JS_DONE();
}

JS_HANDLER(InstanceOf) {
    JS_LOCALS();
    bool result = false;
    ok = jsInstanceOf(realm, r[ip->b], r[ip->c], &result);
    r[ip->a] = jsBool(result);
    JS_DONE();
}

JS_HANDLER(Add) {
    JS_LOCALS_UNRECORDED();
    if (!jsIsNumber(r[ip->b]) || !jsIsNumber(r[ip->c]))
        JS_RECORD();
    PrJsValue result = kJsUndefined;
    ok = add(realm, r[ip->b], r[ip->c], &result);
    if (ok)
        r[ip->a] = result;
    JS_DONE();
}

// The binary numeric operators from Sub to BitXor: two numbers in place, and any other operands through ToNumeric.
template <JsOp kOp>
JS_HANDLER(Sub) {
    JS_LOCALS_UNRECORDED();
    PrJsValue a = r[ip->b];
    PrJsValue b = r[ip->c];
    if (jsIsNumber(a) && jsIsNumber(b)) {
        r[ip->a] = jsNumber(numberResult<kOp>(jsNumberOf(a), jsNumberOf(b)));
        JS_DONE();
    }
    JS_RECORD();
    PrJsValue result = kJsUndefined;
    ok = numericSlow<kOp>(realm, a, b, &result);
    if (ok)
        r[ip->a] = result;
    JS_DONE();
}

template <JsOp kOp>
JS_HANDLER(Eq) {
    JS_LOCALS();
    bool equal = false;
    ok = jsLooseEquals(realm, r[ip->b], r[ip->c], &equal);
    r[ip->a] = jsBool(kOp == JsOp_Eq ? equal : !equal);
    JS_DONE();
}

template <JsOp kOp>
JS_HANDLER(StrictEq) {
    JS_LOCALS_UNRECORDED();
    bool equal = jsStrictEquals(r[ip->b], r[ip->c]);
    r[ip->a] = jsBool(kOp == JsOp_StrictEq ? equal : !equal);
    JS_DONE();
}

// A relational comparison's result (ecma262/#sec-relational-operators), Lt, Le, Gt or Ge: two numbers' in place, and
// any other values' as IsLessThan (ecma262/#sec-islessthan) finds it. Returns false if it threw.
template <JsOp kOp>
PR_FORCE_INLINE bool relational(JsRealm* realm, PrJsValue a, PrJsValue b, bool* out) {
    bool ok = true;
    bool result = false;
    if (jsIsNumber(a) && jsIsNumber(b)) {
        double x = jsNumberOf(a);
        double y = jsNumberOf(b);
        if (kOp == JsOp_Lt)
            result = x < y;
        else if (kOp == JsOp_Le)
            result = x <= y;
        else if (kOp == JsOp_Gt)
            result = x > y;
        else
            result = x >= y;
    } else {
        int less = 0;
        switch (kOp) {
            case JsOp_Lt:
                ok = lessThan(realm, a, b, true, &less);
                result = less == 1;
                break;
            case JsOp_Gt:
                ok = lessThan(realm, b, a, false, &less);
                result = less == 1;
                break;
            case JsOp_Le:
                ok = lessThan(realm, b, a, false, &less);
                result = less == 0;
                break;
            default:
                ok = lessThan(realm, a, b, true, &less);
                result = less == 0;
                break;
        }
    }
    *out = result;
    return ok;
}

template <JsOp kOp>
JS_HANDLER(Lt) {
    JS_LOCALS_UNRECORDED();
    if (!jsIsNumber(r[ip->b]) || !jsIsNumber(r[ip->c]))
        JS_RECORD();
    bool result = false;
    ok = relational<kOp>(realm, r[ip->b], r[ip->c], &result);
    r[ip->a] = jsBool(result);
    JS_DONE();
}

// The unary numeric operators on a BigInt, which ToNumeric gave: -, ~, ++ and --, and ToNumeric itself.
template <JsOp kOp>
PrJsValue bigIntUnary(JsHeap* heap, PrJsValue value) {
    switch (kOp) {
        case JsOp_Neg:
            return jsBigIntNegate(heap, value);
        case JsOp_BitNot:
            return jsBigIntNot(heap, value);
        case JsOp_Inc:
            return jsBigIntIncrement(heap, value, 1);
        case JsOp_Dec:
            return jsBigIntIncrement(heap, value, -1);
        default:
            return value;
    }
}

// The unary numeric operators: a number in place, and any other operand through ToNumeric, or for ToNumber, through
// ToNumber, which a BigInt fails.
template <JsOp kOp>
JS_HANDLER(Neg) {
    JS_LOCALS_UNRECORDED();
    double x = 0;
    PrJsValue v = r[ip->b];
    if (jsIsNumber(v)) {
        x = jsNumberOf(v);
    } else {
        JS_RECORD();
        if (kOp == JsOp_ToNumber) {
            ok = jsToNumber(realm, v, &x);
        } else {
            PrJsValue numeric = kJsUndefined;
            ok = jsToNumeric(realm, v, &numeric);
            if (ok && jsIsBigInt(numeric)) {
                r[ip->a] = bigIntUnary<kOp>(heap, numeric);
                JS_DONE();
            }
            if (ok)
                x = jsNumberOf(numeric);
        }
    }
    double result = x;
    if (kOp == JsOp_Neg)
        result = -x;
    else if (kOp == JsOp_BitNot)
        result = ~toInt32(x);
    else if (kOp == JsOp_Inc)
        result = x + 1;
    else if (kOp == JsOp_Dec)
        result = x - 1;
    if (ok)
        r[ip->a] = jsNumber(result);
    JS_DONE();
}

JS_HANDLER(Not) {
    JS_LOCALS_UNRECORDED();
    r[ip->a] = jsBool(!jsToBoolean(r[ip->b]));
    JS_DONE();
}

JS_HANDLER(Typeof) {
    JS_LOCALS_UNRECORDED();
    r[ip->a] = jsCellValue(jsTypeof(heap, r[ip->b]));
    JS_DONE();
}

JS_HANDLER(ToString) {
    JS_LOCALS();
    JsString* string = nullptr;
    ok = jsToString(realm, r[ip->b], &string);
    if (ok)
        r[ip->a] = jsCellValue(string);
    JS_DONE();
}

JS_HANDLER(Jump) {
    JS_LOCALS_UNRECORDED();
    next = ip + int32_t(ip->a);
    JS_DONE();
}

JS_HANDLER(JumpIfTrue) {
    JS_LOCALS_UNRECORDED();
    next = jsToBoolean(r[ip->a]) ? ip + int32_t(ip->b) : ip + 1;
    JS_DONE();
}

JS_HANDLER(JumpIfFalse) {
    JS_LOCALS_UNRECORDED();
    next = jsToBoolean(r[ip->a]) ? ip + 1 : ip + int32_t(ip->b);
    JS_DONE();
}

JS_HANDLER(JumpIfNullish) {
    JS_LOCALS_UNRECORDED();
    next = jsIsNullish(r[ip->a]) ? ip + int32_t(ip->b) : ip + 1;
    JS_DONE();
}

// A comparison of `kOp` and the jump of the condition that it is, which jumps if the comparison is `kWhen`.
template <JsOp kOp, bool kWhen>
JS_HANDLER(JumpOn) {
    JS_LOCALS_UNRECORDED();
    bool result = false;
    if (kOp == JsOp_StrictEq || kOp == JsOp_StrictNe) {
        result = jsStrictEquals(r[ip->a], r[ip->b]) == (kOp == JsOp_StrictEq);
    } else {
        if (!jsIsNumber(r[ip->a]) || !jsIsNumber(r[ip->b]))
            JS_RECORD();
        ok = relational<kOp>(realm, r[ip->a], r[ip->b], &result);
    }
    if (ok && result == kWhen)
        next = ip + int32_t(ip->c);
    JS_DONE();
}

JS_HANDLER(NewObject) {
    JS_LOCALS();
    uint32_t slots =
        ip->b > jsObjectDefaultSlots(JsObjectClass_Plain) ? ip->b : jsObjectDefaultSlots(JsObjectClass_Plain);
    r[ip->a] = jsCellValue(jsObjectCreateWithSlots(heap, realm->objectPrototype, JsObjectClass_Plain,
        JsObjectClass_Plain, slots));
    JS_DONE();
}

JS_HANDLER(NewArray) {
    JS_LOCALS();
    r[ip->a] = jsCellValue(jsArrayCreate(heap, realm, 0));
    JS_DONE();
}

JS_HANDLER(NewRegExp) {
    JS_LOCALS();
    // Each evaluation of a literal makes a RegExp of its own, which shares the literal's regex.
    PrRegex* regex = code->regexes.data[ip->d];
    prRegexRetain(regex);
    r[ip->a] = jsCellValue(jsRegExpMake(realm, jsStringOf(code->constants.data[ip->b]), JsRegExpFlags(ip->c), regex));
    JS_DONE();
}

JS_HANDLER(ArrayPush) {
    JS_LOCALS();
    jsArrayPush(jsObjectOf(r[ip->a]), r[ip->b]);
    JS_DONE();
}

JS_HANDLER(ArrayHole) {
    JS_LOCALS();
    JsArrayObject* array = jsAs<JsArrayObject>(jsObjectOf(r[ip->a]));
    jsArraySetLength(array, array->length + 1);
    JS_DONE();
}

JS_HANDLER(ArraySpread) {
    JS_LOCALS();
    ok = arraySpread(realm, jsObjectOf(r[ip->a]), r[ip->b]);
    JS_DONE();
}

JS_HANDLER(CopyDataProperties) {
    JS_LOCALS();
    JsArrayObject* excluded = ip->c == kJsNone ? nullptr : jsAs<JsArrayObject>(jsObjectOf(r[ip->c]));
    ok = copyDataProperties(realm, jsObjectOf(r[ip->a]), r[ip->b], excluded);
    JS_DONE();
}

JS_HANDLER(RequireObjectCoercible) {
    JS_LOCALS();
    if (jsIsNullish(r[ip->a]))
        ok = jsThrow(realm, PrJsErrorKind_TypeError, jsIsNull(r[ip->a]) ? "cannot destructure null" :
            "cannot destructure undefined");
    JS_DONE();
}

template <JsOp kOp>
JS_HANDLER(DefineField) {
    JS_LOCALS();
    JsObject* object = jsObjectOf(r[ip->a]);
    JsKey key = {};
    ok = jsToPropertyKey(realm, r[ip->b], &key);
    if (ok && kOp == JsOp_DefineField) {
        jsDefineOwn(heap, object, key, r[ip->c], JsPropertyFlag_Default);
    } else if (ok) {
        JsProperty found = jsFindOwn(heap, object, key);
        JsAccessor* accessor = nullptr;
        if (found.value != nullptr && (found.flags & JsPropertyFlag_Accessor) != 0) {
            accessor = static_cast<JsAccessor*>(jsCellOf(*found.value));
        } else {
            accessor = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
            jsDefineOwn(heap, object, key, jsCellValue(accessor), JsPropertyFlag_Enumerable |
                JsPropertyFlag_Configurable | JsPropertyFlag_Accessor);
        }
        jsWriteBarrier(accessor);
        (kOp == JsOp_DefineGetter ? accessor->getter : accessor->setter) = r[ip->c];
    }
    JS_DONE();
}

JS_HANDLER(Closure) {
    JS_LOCALS();
    r[ip->a] = jsCellValue(jsFunctionCreate(realm, code->functions.data[ip->b], environment));
    JS_DONE();
}

JS_HANDLER(Call) {
    JS_LOCALS();
    next = ip + 2;
    uint32_t dst = ip->a;
    PrJsValue callee = r[ip->b];
    PrJsValue receiver = ip->c != kJsNone ? r[ip->c] : kJsUndefined;
    const PrJsValue* args = nullptr;
    uint32_t argc = 0;
    callArguments(r, ip->d, ip[1].a, &args, &argc);
    JsObject* function = jsObjectOf(callee);
    if (function == nullptr || !jsIsCallable(function)) {
        ok = throwNotCallable(realm, code, start, " is not a function");
        JS_DONE();
    }
    // A function of script runs in this chain, as a call of an activation, unless it constructs or suspends.
    if (function->objectClass == JsObjectClass_Function &&
            (jsAs<JsFunctionObject>(function)->code->flags & JsCodeFlag_OwnExecution) == 0) {
        JsExecution* call = enterCall(realm, execution, r, environment, next, &r[dst], jsAs<JsFunctionObject>(function),
            receiver, args, argc);
        if (call == nullptr) {
            ok = false;
            JS_DONE();
        }
        JS_CONTINUE(call->code->instructions.data, heap->stack.data + call->frame->base, call->frame->environment, call);
    }
    PrJsValue result = kJsUndefined;
    ok = jsCall(realm, callee, receiver, args, argc, &result);
    if (ok)
        r[dst] = result;
    JS_DONE();
}

JS_HANDLER(New) {
    JS_LOCALS();
    uint32_t dst = ip->a;
    PrJsValue callee = r[ip->b];
    const PrJsValue* args = nullptr;
    uint32_t argc = 0;
    callArguments(r, ip->c, ip->d, &args, &argc);
    if (!jsIsConstructor(callee)) {
        ok = throwNotCallable(realm, code, start, " is not a constructor");
        JS_DONE();
    }
    PrJsValue result = kJsUndefined;
    ok = jsConstruct(realm, callee, args, argc, callee, &result);
    if (ok)
        r[dst] = result;
    JS_DONE();
}

// A call of the name eval (ecma262/#sec-function-calls-runtime-semantics-evaluation): a direct eval
// (ecma262/#sec-performeval) of the string that it is given, in the scopes around the call, if the callee is the
// realm's %eval%, and a call of the callee otherwise.
JS_HANDLER(CallEval) {
    JS_LOCALS();
    next = ip + 2;
    uint32_t dst = ip->a;
    PrJsValue callee = r[ip->b];
    PrJsValue receiver = ip->c != kJsNone ? r[ip->c] : kJsUndefined;
    const PrJsValue* args = nullptr;
    uint32_t argc = 0;
    callArguments(r, ip->d, ip[1].a, &args, &argc);
    JsObject* function = jsObjectOf(callee);
    PrJsValue result = kJsUndefined;
    if (function == nullptr || !jsIsCallable(function)) {
        ok = throwNotCallable(realm, code, start, " is not a function");
    } else if (function != realm->evalFunction) {
        ok = jsCall(realm, callee, receiver, args, argc, &result);
    } else if (argc != 0) {
        // eval returns what is no string as it is.
        result = args[0];
        if (const JsString* source = jsStringOf(args[0]))
            ok = jsDirectEval(realm, code, ip[1].b, environment, r[kJsRegisterThis], jsStringView(source), &result);
    }
    if (ok)
        r[dst] = result;
    JS_DONE();
}

JS_HANDLER(Return) {
    JS_LOCALS();
    *out = r[ip->a];
    jsScopeRestore(heap, mark);
    if (JsActivation* activation = execution->activation) {
        // The caller's register holds the result, and the caller continues after the call.
        leaveCall(heap, activation);
        JS_CONTINUE(activation->returnIp, activation->callerRegisters, activation->callerEnvironment,
            activation->caller);
    }
    jsScopeKeep(heap, *out);
    JS_EXIT(true);
}

JS_HANDLER(DerivedReturn) {
    JS_LOCALS();
    PrJsValue value = r[ip->a];
    PrJsValue self = r[ip->b];
    // [[Construct]] (ecma262/#sec-ecmascript-function-objects-construct-argumentslist-newtarget) checks the result once
    // the constructor's context is gone, so that its errors are of the caller's realm.
    const JsExecution* caller = execution->activation != nullptr ? execution->activation->caller : execution->parent;
    JsRealm* callerRealm = caller != nullptr ? caller->realm : realm;
    if (jsObjectOf(value) == nullptr && !jsIsUndefined(value)) {
        ok = jsThrow(callerRealm, PrJsErrorKind_TypeError, "a derived constructor returned what is not an object");
        JS_DONE();
    }
    if (jsIsUndefined(value) && jsIsHole(self)) {
        ok = jsThrow(callerRealm, PrJsErrorKind_ReferenceError, "a derived constructor did not call super()");
        JS_DONE();
    }
    *out = jsObjectOf(value) != nullptr ? value : self;
    jsScopeRestore(heap, mark);
    jsScopeKeep(heap, *out);
    JS_EXIT(true);
}

JS_HANDLER(NewClass) {
    JS_LOCALS();
    ok = newClass(realm, environment, code->functions.data[ip->b], ip->c == kJsNone ? nullptr : &r[ip->c], &r[ip->a]);
    JS_DONE();
}

JS_HANDLER(DefineMethod) {
    JS_LOCALS();
    ok = defineMethod(realm, jsObjectOf(r[ip->a]), r[ip->b], jsAs<JsFunctionObject>(jsObjectOf(r[ip->c])),
        JsPropertyKind(ip->d));
    JS_DONE();
}

JS_HANDLER(AddField) {
    JS_LOCALS();
    // A computed key before it ran script, which can have made the constructor old.
    JsFunctionObject* constructor = jsAs<JsFunctionObject>(jsObjectOf(r[ip->a]));
    constructor->elements.push(r[ip->b]);
    constructor->elements.push(r[ip->c]);
    constructor->elements.push(jsNumber(JsPropertyKind_Field));
    jsWriteBarrier(constructor);
    JS_DONE();
}

JS_HANDLER(AddPrivateMethod) {
    JS_LOCALS();
    JsFunctionObject* constructor = jsAs<JsFunctionObject>(jsObjectOf(r[ip->a]));
    JsFunctionObject* function = jsAs<JsFunctionObject>(jsObjectOf(r[ip->c]));
    JsPropertyKind kind = JsPropertyKind(ip->d);
    nameMethod(heap, function, jsKeyOfPrivate(r[ip->b]), kind);
    // An instance's private method has the class's prototype as its home, as its other methods do.
    function->home = constructor->home;
    jsWriteBarrier(function);
    constructor->elements.push(r[ip->b]);
    constructor->elements.push(r[ip->c]);
    constructor->elements.push(jsNumber(kind));
    jsWriteBarrier(constructor);
    JS_DONE();
}

JS_HANDLER(DefinePrivateMethod) {
    JS_LOCALS();
    JsObject* object = jsObjectOf(r[ip->a]);
    JsFunctionObject* function = jsAs<JsFunctionObject>(jsObjectOf(r[ip->c]));
    JsPropertyKind kind = JsPropertyKind(ip->d & ~kJsPrivatePairHalf);
    JsKey key = jsKeyOfPrivate(r[ip->b]);
    nameMethod(heap, function, key, kind);
    function->home = object;
    ok = privateMethodAdd(realm, object, key, r[ip->c], kind, (ip->d & kJsPrivatePairHalf) == 0);
    JS_DONE();
}

JS_HANDLER(DefineOwnField) {
    JS_LOCALS();
    JsKey key = {};
    ok = jsToPropertyKey(realm, r[ip->b], &key);
    if (ok && jsKeyIsPrivate(heap, key))
        ok = privateFieldAdd(realm, jsObjectOf(r[ip->a]), key, r[ip->c]);
    else if (ok)
        ok = jsCreateDataProperty(realm, jsObjectOf(r[ip->a]), key, r[ip->c]);
    JS_DONE();
}

JS_HANDLER(NewPrivateName) {
    JS_LOCALS();
    JsSymbol* symbol = jsSymbolCreate(heap, jsStringOf(code->constants.data[ip->b]));
    symbol->isPrivate = true;
    r[ip->a] = jsCellValue(symbol);
    JS_DONE();
}

JS_HANDLER(GetPrivate) {
    JS_LOCALS();
    PrJsValue value = kJsUndefined;
    ok = jsPrivateGet(realm, r[ip->b], jsKeyOfPrivate(r[ip->c]), &value);
    if (ok)
        r[ip->a] = value;
    JS_DONE();
}

JS_HANDLER(SetPrivate) {
    JS_LOCALS();
    ok = jsPrivateSet(realm, r[ip->a], jsKeyOfPrivate(r[ip->b]), r[ip->c]);
    JS_DONE();
}

JS_HANDLER(HasPrivate) {
    JS_LOCALS();
    JsObject* object = jsObjectOf(r[ip->b]);
    if (object == nullptr) {
        ok = jsThrow(realm, PrJsErrorKind_TypeError, "the right of in is not an object");
        JS_DONE();
    }
    r[ip->a] = jsBool(jsFindOwn(heap, object, jsKeyOfPrivate(r[ip->c])).value != nullptr);
    JS_DONE();
}

JS_HANDLER(SetHome) {
    JS_LOCALS();
    jsAs<JsFunctionObject>(jsObjectOf(r[ip->a]))->home = jsObjectOf(r[ip->b]);
    JS_DONE();
}

JS_HANDLER(SetFunctionName) {
    JS_LOCALS();
    JsKey key = {};
    ok = jsToPropertyKey(realm, r[ip->b], &key);
    if (ok)
        nameMethod(heap, jsObjectOf(r[ip->a]), key, JsPropertyKind(ip->c));
    JS_DONE();
}

JS_HANDLER(ToKey) {
    JS_LOCALS();
    JsKey key = {};
    ok = jsToPropertyKey(realm, r[ip->b], &key);
    if (ok)
        r[ip->a] = key.isIndex ? jsNumber(key.value) : jsKeyValue(heap, key);
    JS_DONE();
}

JS_HANDLER(SuperCall) {
    JS_LOCALS();
    next = ip + 2;
    uint32_t dst = ip->a;
    JsObject* function = jsObjectOf(r[ip->b]);
    PrJsValue newTarget = r[ip->c];
    const PrJsValue* args = nullptr;
    uint32_t argc = 0;
    callArguments(r, ip->d, ip[1].a, &args, &argc);
    PrJsValue parent = function->proto != nullptr ? jsCellValue(function->proto) : kJsNull;
    if (!jsIsConstructor(parent)) {
        ok = jsThrow(realm, PrJsErrorKind_TypeError, "the parent class is not a constructor");
        JS_DONE();
    }
    PrJsValue result = kJsUndefined;
    ok = jsConstruct(realm, parent, args, argc, newTarget, &result);
    if (ok)
        r[dst] = result;
    JS_DONE();
}

JS_HANDLER(InitThis) {
    JS_LOCALS();
    if (!jsIsHole(r[ip->a]))
        ok = jsThrow(realm, PrJsErrorKind_ReferenceError, "super() is called twice");
    JS_DONE();
}

JS_HANDLER(InitFields) {
    JS_LOCALS();
    ok = jsInitializeFields(realm, jsObjectOf(r[ip->a]), jsAs<JsFunctionObject>(jsObjectOf(r[ip->b])));
    JS_DONE();
}

JS_HANDLER(SuperBase) {
    JS_LOCALS();
    // A home object is ordinary, so its [[GetPrototypeOf]] reads its prototype.
    JsObject* home = jsAs<JsFunctionObject>(jsObjectOf(r[ip->b]))->home;
    r[ip->a] = home != nullptr && home->proto != nullptr ? jsCellValue(home->proto) : kJsNull;
    JS_DONE();
}

// The base of a super reference as GetValue and PutValue take it, ToObject of the base: null throws.
JsObject* PR_NULLABLE superBaseObject(JsRealm* realm, PrJsValue base) {
    JsObject* object = jsObjectOf(base);
    if (object == nullptr)
        jsThrow(realm, PrJsErrorKind_TypeError, "super has no prototype to reach");
    return object;
}

JS_HANDLER(SuperGet) {
    JS_LOCALS();
    JsObject* base = superBaseObject(realm, r[ip->b]);
    JsKey key = {};
    ok = base != nullptr && jsToPropertyKey(realm, r[ip->c], &key) && jsGetFrom(realm, base, key, r[ip->d], &r[ip->a]);
    JS_DONE();
}

JS_HANDLER(SuperSet) {
    JS_LOCALS();
    JsObject* base = superBaseObject(realm, r[ip->a]);
    JsKey key = {};
    ok = base != nullptr && jsToPropertyKey(realm, r[ip->b], &key) &&
        jsSetOn(realm, base, key, r[ip->c], r[ip->d], execution->strict);
    JS_DONE();
}

JS_HANDLER(ThrowSuperDelete) {
    JS_LOCALS();
    ok = jsThrow(realm, PrJsErrorKind_ReferenceError, "a super property cannot be deleted");
    JS_DONE();
}

JS_HANDLER(Throw) {
    JS_LOCALS();
    ok = jsThrowValue(heap, r[ip->a]);
    JS_DONE();
}

JS_HANDLER(ThrowConst) {
    JS_LOCALS();
    PrRawString text = prRawStringCopy(jsStringView(jsNameString(heap, ip->a)));
    prRawStringAppend(&text, " is a constant");
    ok = jsThrow(realm, PrJsErrorKind_TypeError, prRawStringView(&text));
    prRawStringReset(&text);
    JS_DONE();
}

JS_HANDLER(ForInStart) {
    JS_LOCALS();
    PrJsValue value = r[ip->b];
    JsObject* object = nullptr;
    if (!jsIsNullish(value))
        ok = jsToObject(realm, value, &object);
    JsObject* iterator = nullptr;
    if (ok && (ok = keysIterator(realm, object, &iterator)))
        r[ip->a] = jsCellValue(iterator);
    JS_DONE();
}

JS_HANDLER(ForInNext) {
    JS_LOCALS();
    JsInternalObject* iterator = jsAs<JsInternalObject>(jsObjectOf(r[ip->b]));
    bool done = false;
    PrJsValue value = kJsUndefined;
    ok = keysNext(realm, iterator, &value, &done);
    if (ok && done) {
        next = ip + int32_t(ip->c);
        JS_DONE();
    }
    r[ip->a] = value;
    JS_DONE();
}

JS_HANDLER(GetIterator) {
    JS_LOCALS();
    JsIteratorRecord record = {};
    if (ip->c != 0)
        ok = jsGetAsyncIterator(realm, r[ip->b], &record);
    else
        ok = jsGetIterator(realm, r[ip->b], &record);
    if (ok) {
        r[ip->a] = record.iterator;
        r[ip->a + 1] = record.next;
    }
    JS_DONE();
}

JS_HANDLER(IteratorStep) {
    JS_LOCALS();
    JsIteratorRecord record = {r[ip->b], r[ip->b + 1]};
    bool done = false;
    PrJsValue value = kJsUndefined;
    ok = jsIteratorStep(realm, record, &value, &done);
    if (ok && done) {
        next = ip + int32_t(ip->c);
        JS_DONE();
    }
    r[ip->a] = value;
    JS_DONE();
}

JS_HANDLER(IteratorClose) {
    JS_LOCALS();
    ok = jsIteratorClose(realm, r[ip->a]);
    JS_DONE();
}

JS_HANDLER(InitialYield) {
    JS_LOCALS();
    // OrdinaryCreateFromConstructor (ecma262/#sec-ordinarycreatefromconstructor) of the function, whose prototype the
    // generator inherits. A module's body is its own state, which no script reaches.
    bool module = (code->flags & JsCodeFlag_Module) != 0;
    bool async = (code->flags & JsCodeFlag_Async) != 0;
    JsObject* proto = nullptr;
    JsObjectClass objectClass = JsObjectClass_ModuleState;
    if (!module) {
        PrJsValue prototype = kJsUndefined;
        ok = jsGet(realm, jsCellValue(frame->callee), jsKeyName(heap->namePrototype), &prototype);
        if (!ok)
            JS_DONE();
        proto = jsObjectOf(prototype);
        if (proto == nullptr)
            proto = async ? realm->asyncGeneratorPrototype : realm->generatorPrototype;
        objectClass = async ? JsObjectClass_AsyncGenerator : JsObjectClass_Generator;
    }
    JsInternalObject* generator = jsObjectCreateAs<JsInternalObject>(heap, proto, objectClass);
    generator->target = frame->callee;
    generator->code = code;
    generator->magic = JsGeneratorState_SuspendedStart;
    suspend(generator, r, code->registerCount, environment, start + 1);
    *out = jsCellValue(generator);
    frame->suspended = true;
    jsScopeRestore(heap, mark);
    jsScopeKeep(heap, *out);
    JS_EXIT(true);
}

JS_HANDLER(Yield) {
    JS_LOCALS();
    // Resuming reads the yield's operands again, for the registers that take what it receives.
    PrJsValue yielded = r[ip->b];
    if (ip->c == 0)
        yielded = jsCellValue(jsIterResult(realm, yielded, false));
    suspend(frame->generator, r, code->registerCount, environment, start);
    *out = yielded;
    frame->suspended = true;
    jsScopeRestore(heap, mark);
    jsScopeKeep(heap, *out);
    JS_EXIT(true);
}

JS_HANDLER(AsyncStart) {
    JS_LOCALS();
    JsInternalObject* state = jsObjectCreateAs<JsInternalObject>(heap, nullptr, JsObjectClass_AsyncFunction);
    state->target = frame->callee;
    state->code = code;
    state->magic = JsGeneratorState_Executing;
    state->primitive = jsCellValue(jsPromiseCreate(realm));
    frame->generator = state;
    // Until it first awaits, only this call holds the state, which stays in the scope below the mark that the call's
    // safepoints end the scope at.
    execution->mark = heap->scope.count;
    JS_DONE();
}

JS_HANDLER(Await) {
    JS_LOCALS();
    // Await: the value's promise resumes the frame when it settles, and the call returns until then.
    JsInternalObject* promise = nullptr;
    ok = jsPromiseResolveValue(realm, r[ip->b], &promise);
    if (!ok)
        JS_DONE();
    JsInternalObject* state = frame->generator;
    JsNativeObject* onFulfilled = jsNativeCreate(realm, "", 1, asyncResume, JsResume_Next);
    onFulfilled->target = state;
    JsNativeObject* onRejected = jsNativeCreate(realm, "", 1, asyncResume, JsResume_Throw);
    onRejected->target = state;
    jsPromiseThen(realm, promise, jsCellValue(onFulfilled), jsCellValue(onRejected));
    suspend(state, r, code->registerCount, environment, start);
    *out = kJsUndefined;
    frame->suspended = true;
    frame->awaiting = true;
    jsScopeRestore(heap, mark);
    JS_EXIT(true);
}

JS_HANDLER(DelegateStep) {
    JS_LOCALS();
    PrJsValue* iterator = &r[ip->b];
    PrJsValue received = r[ip->c];
    JsResume mode = JsResume(jsNumberOf(r[ip->c + 1]));
    PrJsValue result = kJsUndefined;
    PrJsValue method = iterator[1];
    if (mode != JsResume_Next) {
        JsKey key = jsKeyName(jsNameFromText(heap, mode == JsResume_Throw ? "throw" : "return"));
        ok = jsGetMethod(realm, iterator[0], key, &method);
        if (ok && jsIsUndefined(method)) {
            if (mode == JsResume_Return) {
                next = ip + int32_t(ip->d);
                JS_DONE();
            }
            // The delegate cannot take the exception: it closes, and the protocol's error is thrown.
            ok = jsIteratorClose(realm, iterator[0]) &&
                jsThrow(realm, PrJsErrorKind_TypeError, "yield*'s iterator has no throw method");
        }
    }
    ok = ok && jsCall(realm, method, iterator[0], &received, 1, &result);
    if (ok && jsObjectOf(result) == nullptr)
        ok = jsThrow(realm, PrJsErrorKind_TypeError, "an iterator's result is not an object");
    if (ok)
        r[ip->a] = result;
    JS_DONE();
}

JS_HANDLER(RequireObject) {
    JS_LOCALS();
    if (jsObjectOf(r[ip->a]) == nullptr)
        ok = jsThrow(realm, PrJsErrorKind_TypeError, "an iterator's result is not an object");
    JS_DONE();
}

JS_HANDLER(ThrowError) {
    JS_LOCALS();
    ok = jsThrow(realm, PrJsErrorKind(ip->b), jsStringView(jsStringOf(code->constants.data[ip->a])));
    JS_DONE();
}

JS_HANDLER(GetImport) {
    JS_LOCALS();
    ok = jsModuleGetImport(realm, code->module, ip->b, &r[ip->a]);
    JS_DONE();
}

JS_HANDLER(ImportMeta) {
    JS_LOCALS();
    r[ip->a] = jsCellValue(jsModuleImportMeta(realm, code->module));
    JS_DONE();
}

JS_HANDLER(ImportCall) {
    JS_LOCALS();
    PrJsValue options = ip->c != kJsNone ? r[ip->c] : kJsUndefined;
    r[ip->a] = jsCellValue(jsModuleImport(realm, code->module, code->source, r[ip->b], options));
    ok = !heap->terminating;
    JS_DONE();
}

JS_HANDLER(IteratorCloseQuiet) {
    JS_LOCALS();
    // The exception that leaves the loop is in a register, so nothing is pending here.
    jsIteratorCloseQuietly(realm, r[ip->a]);
    ok = !heap->terminating;
    JS_DONE();
}

JS_HANDLER(Arguments) {
    JS_LOCALS();
    r[ip->a] = jsCellValue(argumentsObject(frame, environment));
    JS_DONE();
}

JS_HANDLER(Rest) {
    JS_LOCALS();
    uint32_t first = ip->b;
    JsObject* rest = jsArrayCreate(heap, realm, 0);
    for (uint32_t i = first; i < frame->argc; ++i)
        jsArrayPush(rest, frame->args[i]);
    r[ip->a] = jsCellValue(rest);
    JS_DONE();
}

JS_HANDLER(Safepoint) {
    JS_LOCALS_UNRECORDED();
    // Every value of the frame is in its registers here, so its temporaries' scope can end, but for the environment of
    // the block that it runs in, which only this call holds.
    jsScopeRestore(heap, mark);
    if (environment != nullptr)
        heap->scope.push(environment);
    jsMaybeCollect(heap);
    // The interrupt check (jsCheckInterrupt), which records the instruction for the error that stops script, if it
    // does.
    if (heap->interruptFn != nullptr && --heap->interruptCountdown == 0) {
        JS_RECORD();
        ok = jsAskInterrupt(realm);
    }
    JS_DONE();
}

JS_HANDLER(Invalid) {
    JS_LOCALS();
    ok = jsThrow(realm, PrJsErrorKind_Error, "invalid instruction");
    JS_DONE();
}

// An exception: the innermost try block that covers the instruction that threw takes it, or the execution ends with it
// pending.
JS_HANDLER(Raise) {
    JS_LOCALS();
    start = uint32_t(execution->raising - code->instructions.data);
    if (JsObject* pending = heap->pendingStack) {
        if (jsObjectOf(heap->exception) == pending && heap->pendingStackFrame == execution)
            jsErrorCaptureStack(heap, pending, execution->raising);
        heap->pendingStack = nullptr;
        heap->pendingStackFrame = nullptr;
    }
    const JsHandler* handler = nullptr;
    if (heap->terminating || !findHandler(code, start, &handler)) {
        jsScopeRestore(heap, mark);
        if (JsActivation* activation = execution->activation) {
            // The call that the activation runs throws, in its caller, at the call.
            leaveCall(heap, activation);
            activation->caller->raising = activation->returnIp - kJsCallWidth;
            JS_CONTINUE(&kJsRaise, activation->callerRegisters, activation->callerEnvironment, activation->caller);
        }
        JS_EXIT(false);
    }
    r[handler->exception] = heap->exception;
    heap->exception = kJsUndefined;
    heap->hasException = false;
    JS_DISPATCH(code->instructions.data + handler->target);
}

// Runs the instructions from `ip` until the execution ends. It is a function of its own, whose frame holds nothing
// whose address a handler could need: the handlers preserve no registers, and a frame whose locals a sanitizer moves
// off the stack keeps its base in a register that they clobber.
PR_NOINLINE void run(const JsInstruction* ip, PrJsValue* r, JsEnvironment* PR_NULLABLE environment, JsHeap* heap,
        JsExecution* execution) {
#if JS_TAIL_CALLS
    ip->handler(ip, r, environment, heap, execution);
#else
    execution->current = execution;
    execution->registers = r;
    execution->environment = environment;
    while (ip != nullptr)
        ip = ip->handler(ip, execution->registers, execution->environment, heap, execution->current);
#endif
}

// The execution of script that runs innermost, or null while none runs: the top activation if it runs in the chain of
// the execution that a native call entered last, and otherwise that execution.
JsExecution* PR_NULLABLE innermost(JsHeap* heap) {
    JsExecution* entered = heap->entered;
    if (entered == nullptr || heap->activationCount == 0)
        return entered;
    JsExecution* top = &heap->activations[heap->activationCount - 1].execution;
    return top->root == entered ? top : entered;
}

bool execute(JsFrame* frame, PrJsValue* out) {
    JsRealm* realm = frame->realm;
    JsHeap* heap = realm->heap;
    JsCode* code = frame->code;
    uint32_t mark = heap->scope.count;
    jsMaybeCollect(heap);
    if (!jsCheckInterrupt(realm)) {
        jsScopeRestore(heap, mark);
        return false;
    }
    JsExecution execution = {
        .frame = frame,
        .out = out,
        .realm = realm,
        .code = code,
        .mark = mark,
        .strict = (code->flags & JsCodeFlag_Strict) != 0,
        .parent = innermost(heap),
    };
    execution.root = &execution;
    JsRealm* outer = heap->scriptRealm;
    heap->scriptRealm = realm;
    JsExecution* entered = heap->entered;
    heap->entered = &execution;
    run(code->instructions.data + frame->pc, heap->stack.data + frame->base, frame->environment, heap, &execution);
    heap->entered = entered;
    heap->scriptRealm = outer;
    return execution.ok;
}

JsDescriptor dataDescriptor(PrJsValue value, bool writable, bool enumerable, bool configurable) {
    return {
        .fields = JsDescriptorField_Value | JsDescriptorField_Writable | JsDescriptorField_Enumerable |
            JsDescriptorField_Configurable,
        .writable = writable,
        .enumerable = enumerable,
        .configurable = configurable,
        .value = value,
        .get = kJsUndefined,
        .set = kJsUndefined,
    };
}

// OrdinaryGetOwnProperty (ecma262/#sec-ordinarygetownproperty), with the exotic objects' own: an array's length, a
// String object's code units and a host collection's indices, which are read-only, enumerable and configurable
// (webidl/#legacy-platform-object-getownproperty).
bool ordinaryGetOwn(JsRealm* realm, JsObject* object, JsKey key, JsDescriptor* out) {
    JsHeap* heap = realm->heap;
    *out = {};
    double number = 0;
    if (typedArrayKey(heap, object, key, &number)) {
        const JsInternalObject* array = jsAs<JsInternalObject>(object);
        // An element of an immutable buffer is neither writable nor configurable.
        bool mutableElement = !jsViewImmutable(array);
        if (jsTypedArrayHasIndex(array, number))
            *out = dataDescriptor(jsTypedArrayGet(realm->heap, array, number), mutableElement, true, mutableElement);
        return true;
    }
    if (isArrayLength(heap, object, key)) {
        *out = dataDescriptor(jsNumber(jsAs<JsArrayObject>(object)->length), !object->lengthReadOnly, false, false);
        return true;
    }
    PrJsValue indexed = kJsUndefined;
    if (hostIndexed(realm, object, key, &indexed)) {
        *out = dataDescriptor(indexed, jsHostClassOf(object)->indexSetFn != nullptr, true, true);
        return true;
    }
    PrJsValue named = kJsUndefined;
    if (namedOwn(realm, object, key, &named)) {
        *out = dataDescriptor(named, true, false, true);
        return true;
    }
    if (hostNamed(realm, object, key, &named)) {
        const PrJsHostClass* hostClass = jsHostClassOf(object);
        *out = dataDescriptor(named, hostClass->namedSetFn != nullptr,
            (hostClass->namedFlags & PrJsNamedFlag_Unenumerable) == 0, true);
        return true;
    }
    JsProperty found = jsFindOwn(heap, object, key);
    if (found.value == nullptr && found.flags == 0)
        return true;
    bool enumerable = (found.flags & JsPropertyFlag_Enumerable) != 0;
    bool configurable = (found.flags & JsPropertyFlag_Configurable) != 0;
    if (found.value == nullptr) {
        const JsString* string = jsStringOf(jsAs<JsInternalObject>(object)->primitive);
        PrJsValue unit = jsCellValue(jsStringSlice(heap, string, key.value, key.value + 1));
        *out = dataDescriptor(unit, false, true, false);
        return true;
    }
    if ((found.flags & JsPropertyFlag_Accessor) != 0) {
        const JsAccessor* accessor = static_cast<const JsAccessor*>(jsCellOf(*found.value));
        // A class's placeholder is its constructor's property to script, which the class takes once it is made.
        if (jsClassIsPlaceholder(accessor->getter)) {
            jsClassBuildFor(accessor->getter);
            return ordinaryGetOwn(realm, object, key, out);
        }
        *out = {
            .fields = JsDescriptorField_Get | JsDescriptorField_Set | JsDescriptorField_Enumerable |
                JsDescriptorField_Configurable,
            .enumerable = enumerable,
            .configurable = configurable,
            .value = kJsUndefined,
            .get = accessor->getter,
            .set = accessor->setter,
        };
        return true;
    }
    *out = dataDescriptor(*found.value, (found.flags & JsPropertyFlag_Writable) != 0, enumerable, configurable);
    return true;
}

// Writes a property that ValidateAndApplyPropertyDescriptor (ecma262/#sec-validateandapplypropertydescriptor)
// validated: `descriptor` over `current`, or over the defaults of a new property if `current` has no fields.
void applyDescriptor(JsHeap* heap, JsObject* object, JsKey key, const JsDescriptor& descriptor, const JsDescriptor& current) {
    bool exists = current.fields != 0;
    // A property that changes between data and accessor keeps only its enumerable and configurable attributes.
    bool accessor = descriptor.isAccessor() || (exists && current.isAccessor() && !descriptor.isData());
    bool keeps = exists && accessor == current.isAccessor();
    bool enumerable =
        descriptor.has(JsDescriptorField_Enumerable) ? descriptor.enumerable : exists && current.enumerable;
    bool configurable =
        descriptor.has(JsDescriptorField_Configurable) ? descriptor.configurable : exists && current.configurable;
    JsPropertyFlags flags = 0;
    if (enumerable)
        flags |= JsPropertyFlag_Enumerable;
    if (configurable)
        flags |= JsPropertyFlag_Configurable;
    if (accessor) {
        JsAccessor* cell = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
        cell->getter = descriptor.has(JsDescriptorField_Get) ? descriptor.get : keeps ? current.get : kJsUndefined;
        cell->setter = descriptor.has(JsDescriptorField_Set) ? descriptor.set : keeps ? current.set : kJsUndefined;
        jsDefineOwn(heap, object, key, jsCellValue(cell), flags | JsPropertyFlag_Accessor);
        return;
    }
    bool writable = descriptor.has(JsDescriptorField_Writable) ? descriptor.writable : keeps && current.writable;
    if (writable)
        flags |= JsPropertyFlag_Writable;
    PrJsValue value = kJsUndefined;
    if (descriptor.has(JsDescriptorField_Value))
        value = descriptor.value;
    else if (keeps)
        value = current.value;
    jsDefineOwn(heap, object, key, value, flags);
}

// ArraySetLength (ecma262/#sec-arraysetlength): a new length is converted and checked before the attributes, and a
// length that becomes read-only does so once the elements past it are gone.
bool arraySetLength(JsRealm* realm, JsObject* array, const JsDescriptor& descriptor, bool* done) {
    JsDescriptor checked = descriptor;
    uint32_t length = 0;
    if (descriptor.has(JsDescriptorField_Value)) {
        if (!arrayLengthOf(realm, descriptor.value, &length))
            return false;
        checked.value = jsNumber(length);
    }
    // The conversions may have changed the length's attributes, which are read after them.
    JsDescriptor current = {};
    if (!ordinaryGetOwn(realm, array, jsKeyName(realm->heap->nameLength), &current))
        return false;
    bool shrinks = descriptor.has(JsDescriptorField_Value) && length < jsAs<JsArrayObject>(array)->length;
    bool readOnly = checked.has(JsDescriptorField_Writable) && !checked.writable;
    // A length that shrinks stays writable until its elements are gone, which a read-only length refuses.
    if (shrinks && readOnly)
        checked.writable = true;
    *done = (!shrinks || current.writable) && jsIsCompatiblePropertyDescriptor(array->extensible, checked, current);
    if (!*done)
        return true;
    if (shrinks)
        *done = jsArrayShrink(array, length);
    else if (descriptor.has(JsDescriptorField_Value))
        jsArraySetLength(array, length);
    if (readOnly)
        array->lengthReadOnly = true;
    return true;
}

// OrdinaryDefineOwnProperty (ecma262/#sec-ordinarydefineownproperty), with the exotic objects' own: an array's length
// sets the length, and a host collection's index cannot be defined (webidl/#legacy-platform-object-defineownproperty).
bool ordinaryDefineOwn(JsRealm* realm, JsObject* object, JsKey key, const JsDescriptor& descriptor, bool* done) {
    JsDescriptor current = {};
    if (!ordinaryGetOwn(realm, object, key, &current))
        return false;
    if (isArrayLength(realm->heap, object, key))
        return arraySetLength(realm, object, descriptor, done);
    // An array takes no index at or past a length that is read-only.
    if (object->objectClass == JsObjectClass_Array && key.isIndex && key.value >= jsAs<JsArrayObject>(object)->length &&
            object->lengthReadOnly) {
        *done = false;
        return true;
    }
    // webidl/#legacy-platform-object-defineownproperty: an index of a host collection takes only a data property, whose
    // value its setter sets.
    if (hostIndexes(object, key)) {
        *done = !descriptor.isAccessor() && jsHostClassOf(object)->indexSetFn != nullptr;
        PrJsValue value = descriptor.has(JsDescriptorField_Value) ? descriptor.value : kJsUndefined;
        return !*done || hostIndexSet(realm, object, key, value);
    }
    // A name that the wrapper supports, or one that it has no own property of, takes only a data property, whose value
    // its named property setter sets.
    if (hostNames(object, key) && ((jsHostClassOf(object)->namedFlags & PrJsNamedFlag_OverrideBuiltIns) != 0 ||
            jsFindOwn(realm->heap, object, key).value == nullptr)) {
        const JsWrapperObject* wrapper = jsAs<JsWrapperObject>(object);
        PrJsValue named = kJsUndefined;
        PrRawString text = jsKeyText(realm->heap, key);
        bool creating = !wrapper->hostClass->namedFn(reinterpret_cast<PrJsRealm*>(realm), wrapper->handle,
            prRawStringView(&text), &named);
        prRawStringReset(&text);
        if (wrapper->hostClass->namedSetFn != nullptr) {
            *done = descriptor.isData();
            PrJsValue value = descriptor.has(JsDescriptorField_Value) ? descriptor.value : kJsUndefined;
            return !*done || hostNamedSet(realm, object, key, value);
        }
        if (!creating) {
            *done = false;
            return true;
        }
    }
    *done = jsIsCompatiblePropertyDescriptor(object->extensible, descriptor, current);
    // A String object's code unit cannot change, so a definition that agrees with it writes nothing.
    bool unit = current.fields != 0 && object->objectClass == JsObjectClass_String && key.isIndex &&
        jsFindOwn(realm->heap, object, key).value == nullptr;
    if (*done && !unit)
        applyDescriptor(realm->heap, object, key, descriptor, current);
    return true;
}

// OrdinaryOwnPropertyKeys (ecma262/#sec-ordinaryownpropertykeys): the indices ascending, then the names and then the
// symbols in the order they were added, with an array's length first among its names.
void ordinaryOwnKeys(JsHeap* heap, JsObject* object, RawArray<JsKey>* out) {
    uint32_t first = out->count;
    jsOwnKeys(heap, object, JsKeyFilter_All, out);
    if (object->objectClass != JsObjectClass_Array)
        return;
    uint32_t at = first;
    while (at < out->count && out->data[at].isIndex)
        ++at;
    out->push(jsKeyName(heap->nameLength));
    for (uint32_t k = out->count - 1; k > at; --k)
        out->data[k] = out->data[k - 1];
    out->data[at] = jsKeyName(heap->nameLength);
}

// Makes a number's string: an integer's is its digits, and -0's is 0.
JsString* numberToNewString(JsHeap* heap, double value) {
    if (value > -9007199254740992.0 && value < 9007199254740992.0 && value == prF64Trunc(value)) {
        char digits[kPrU64TextMaxBytes + 1];
        bool negative = value < 0;
        digits[0] = '-';
        uint64_t magnitude = uint64_t(negative ? -value : value);
        size_t size = prU64FormatDecimal(magnitude, digits + (negative ? 1 : 0));
        return literal(heap, {digits, size + (negative ? 1 : 0)});
    }
    // prF64Format writes Number::toString's text: the shortest digits, positional from 1e-7 to 1e21.
    char text[kPrF64TextMaxBytes];
    return literal(heap, {text, prF64Format(value, text)});
}

// Whether an object is the global of its realm that a host made its wrapper (prJsRealmSetGlobalHandle).
bool hostGlobal(JsObject* object) {
    if (object->objectClass != JsObjectClass_Wrapper)
        return false;
    JsRealm* realm = jsAs<JsWrapperObject>(object)->realm;
    return realm != nullptr && realm->global == object;
}

// Returns true for the code of a function that reflects its activations (jsFunctionLegacyInit).
bool legacyReflected(const JsCode* code) {
    constexpr JsCodeFlags kExcluded = JsCodeFlag_Strict | JsCodeFlag_Arrow | JsCodeFlag_Method |
        JsCodeFlag_ClassConstructor | JsCodeFlag_Generator | JsCodeFlag_Async;
    return (code->flags & kExcluded) == 0;
}

// The getter of a sloppy function's caller (magic 0) or arguments (magic 1).
bool functionLegacyGet(JsCallInfo* call) {
    JsObject* object = jsObjectOf(call->receiver);
    if (object == nullptr || object->objectClass != JsObjectClass_Function)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the property is restricted");
    JsFunctionObject* function = jsAs<JsFunctionObject>(object);
    if (!legacyReflected(function->code))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the property is restricted");
    call->result = kJsNull;
    for (JsExecution* e = innermost(call->heap); e != nullptr;) {
        JsExecution* caller = e->activation != nullptr ? e->activation->caller : e->parent;
        if (e->frame->callee != function) {
            e = caller;
            continue;
        }
        if (call->callee->magic == 1) {
            call->result = jsCellValue(argumentsObject(e->frame, nullptr));
        } else if (caller != nullptr && caller->frame->callee != nullptr &&
                legacyReflected(caller->frame->callee->code)) {
            call->result = jsCellValue(caller->frame->callee);
        }
        break;
    }
    return true;
}

// Appends the first line of an error's stack, its name and message, as Error.prototype.toString writes them.
void appendErrorHeader(JsHeap* heap, JsObject* error, PrTextBuffer* header) {
    PrStringView name = errorText(heap, error, heap->nameName, "Error");
    PrStringView message = errorText(heap, error, heap->nameMessage, "");
    prTextBufferAppend(header, name);
    if (message.size != 0) {
        if (name.size != 0)
            prTextBufferAppend(header, ": ");
        prTextBufferAppend(header, message);
    }
}

// The object that a forwarding wrapper presents to script of `realm` (PrJsHostClass::presentsFn), or null after
// throwing a TypeError if it presents none.
JsObject* PR_NULLABLE presented(JsRealm* realm, JsObject* forwarding) {
    const JsWrapperObject* wrapper = jsAs<JsWrapperObject>(forwarding);
    JsObject* target = wrapper->hostClass->presentsFn(wrapper->handle, static_cast<PrJsRealm*>(realm));
    if (target == nullptr)
        jsThrow(realm, PrJsErrorKind_TypeError, "the object presents nothing");
    return target;
}

// [[Construct]] of a constructor, which jsConstruct checks once, along a chain of bound functions to its end.
bool construct(JsRealm* realm, PrJsValue callee, const PrJsValue* PR_NULLABLE args, uint32_t argc, PrJsValue newTarget,
        PrJsValue* out) {
    JsObject* function = jsObjectOf(callee);
    if (function->objectClass == JsObjectClass_Function)
        return constructScript(realm, jsAs<JsFunctionObject>(function), args, argc, newTarget, out);
    if (function->objectClass == JsObjectClass_Native)
        return callNative(realm, jsAs<JsNativeObject>(function), kJsUndefined, args, argc, true, newTarget, out);
    if (function->objectClass == JsObjectClass_Proxy)
        return jsProxyConstruct(realm, function, args, argc, newTarget, out);
    // A bound function constructs its target, and a new.target that is the bound function is the target.
    const JsBoundObject* bound = jsAs<JsBoundObject>(function);
    if (newTarget.bits == callee.bits)
        newTarget = jsCellValue(bound->target);
    JsHeap* heap = realm->heap;
    uint32_t base = heap->stack.count;
    uint32_t total = bound->elements.count + argc;
    if (!heap->stack.room(total))
        return jsThrow(realm, PrJsErrorKind_RangeError, "Maximum call stack size exceeded");
    pushBound(heap, bound, args, argc);
    bool ok = jsStackLevel(realm,
        [&] { return construct(realm, jsCellValue(bound->target), heap->stack.data + base, total, newTarget, out); });
    heap->stack.count = base;
    return ok;
}

// The context of the names that a wrapper's class lists.
struct HostNames {
    JsRealm* realm;
    JsObject* object;
    RawArray<JsKey>* out;
};

// jsOwnPropertyKeys' steps, which leave a symbol key in no scope.
bool ownPropertyKeys(JsRealm* realm, JsObject* object, RawArray<JsKey>* out) {
    if (object->objectClass == JsObjectClass_Proxy)
        return jsProxyOwnKeys(realm, object, out);
    if (object->objectClass == JsObjectClass_Forwarding) {
        JsObject* target = presented(realm, object);
        return target != nullptr && ownPropertyKeys(realm, target, out);
    }
    // A wrapper's indices and then the names that show, before its own properties
    // (webidl/#legacy-platform-object-ownpropertykeys).
    if (const PrJsHostClass* hostClass = jsHostClassOf(object)) {
        PrJsValue value = kJsUndefined;
        for (uint32_t i = 0; hostClass->indexFn != nullptr && hostIndexed(realm, object, jsKeyIndex(i), &value); ++i)
            out->push(jsKeyIndex(i));
        if (hostClass->namesFn != nullptr) {
            HostNames names = {.realm = realm, .object = object, .out = out};
            auto add = [](void* PR_NULLABLE context, PrStringView name) {
                HostNames* at = static_cast<HostNames*>(context);
                JsHeap* heap = at->realm->heap;
                JsKey key = jsKeyOf(heap, jsStringFromText(heap, name));
                PrJsValue named = kJsUndefined;
                if (hostNamed(at->realm, at->object, key, &named))
                    at->out->push(key);
            };
            hostClass->namesFn(reinterpret_cast<PrJsRealm*>(realm), jsAs<JsWrapperObject>(object)->handle, add, &names);
        }
    }
    ordinaryOwnKeys(realm->heap, object, out);
    return true;
}

// jsGetFrom's walk, which leaves a data property's value in no scope.
bool getFrom(JsRealm* realm, JsObject* PR_NULLABLE start, JsKey key, PrJsValue receiver, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    for (JsObject* o = start; o != nullptr; o = o->proto) {
        if (o->objectClass == JsObjectClass_Proxy)
            return jsProxyGet(realm, o, key, receiver, out);
        if (o->objectClass == JsObjectClass_Forwarding) {
            JsObject* target = presented(realm, o);
            return target != nullptr && getFrom(realm, target, key, receiver, out);
        }
        if (isArrayLength(heap, o, key)) {
            *out = jsNumber(jsAs<JsArrayObject>(o)->length);
            return true;
        }
        double number = 0;
        if (typedArrayKey(heap, o, key, &number)) {
            *out = jsTypedArrayGet(realm->heap, jsAs<JsInternalObject>(o), number);
            return true;
        }
        if (hostOwn(realm, o, key, out))
            return true;
        JsProperty found = jsFindOwn(heap, o, key);
        if (found.value != nullptr || (found.flags != 0 && o->objectClass == JsObjectClass_String))
            return readFound(realm, o, found, receiver, key, out);
    }
    *out = kJsUndefined;
    return true;
}

} // namespace

JsOpHandler jsOpHandler(JsOp op) {
    return kJsHandlers.handlers[op];
}

// ---------------------------------------------------------------------------------------------------------------------
// Errors

bool jsThrow(JsRealm* realm, PrJsErrorKind kind, PrStringView message) {
    JsHeap* heap = realm->heap;
    JsObject* error = jsObjectCreate(heap, realm->errorPrototypes[kind], JsObjectClass_Error);
    jsDefineOwn(heap, error, jsKeyName(heap->nameMessage), jsCellValue(literal(heap, message)), JsPropertyFlag_Hidden);
    // The innermost frame's instruction is the one that fails, which its raise names.
    jsErrorCaptureStack(heap, error, nullptr);
    jsThrowValue(heap, jsCellValue(error));
    heap->pendingStack = error;
    heap->pendingStackFrame = innermost(heap);
    return false;
}

void jsErrorCaptureStack(JsHeap* heap, JsObject* error, const JsInstruction* PR_NULLABLE top) {
    PrTextBuffer header = {};
    appendErrorHeader(heap, error, &header);
    jsDefineStack(heap, error, prTextBufferView(&header), top);
    prTextBufferReset(&header);
}

void jsDefineStack(JsHeap* heap, JsObject* object, PrStringView header, const JsInstruction* PR_NULLABLE top) {
    PrTextBuffer text = {};
    prTextBufferAppend(&text, header);
    // A frame that an activation's call left waits at that call, and any other at the call that it records.
    uint32_t count = 0;
    const JsExecution* child = nullptr;
    for (const JsExecution* e = innermost(heap); e != nullptr && count < kStackFrames; ++count) {
        const JsCode* code = e->code;
        const JsInstruction* at = e->at;
        if (child == nullptr && top != nullptr)
            at = top;
        else if (child != nullptr && child->activation != nullptr)
            at = child->activation->returnIp - kJsCallWidth;
        child = e;
        e = e->activation != nullptr ? e->activation->caller : e->parent;
        prTextBufferAppend(&text, "\n    at ");
        bool named = code->name != kJsNone && !jsNameIsSymbol(code->name);
        if (named) {
            prTextBufferAppend(&text, jsStringView(jsNameString(heap, code->name)));
            prTextBufferAppend(&text, " (");
        }
        prTextBufferAppend(&text, code->source != nullptr ? jsStringView(code->source) : PrStringView{"<anonymous>"});
        uint32_t pc = at != nullptr ? uint32_t(at - code->instructions.data) : 0;
        if (pc < code->lines.count) {
            prTextBufferAppendChar(&text, ':');
            prTextBufferAppendU64(&text, code->lines.data[pc], 10);
            // The innermost frame is where the error was made.
            if (count == 0)
                jsSetLocation(heap, object, code->source, code->lines.data[pc]);
        }
        if (named)
            prTextBufferAppendChar(&text, ')');
    }
    jsSetStack(heap, object, jsStringFromText(heap, prTextBufferView(&text)));
    prTextBufferReset(&text);
}

const JsString* PR_NULLABLE jsObjectStack(JsHeap* heap, const JsObject* object) {
    JsProperty found = jsFindOwn(heap, const_cast<JsObject*>(object), jsKeyName(jsSymbolName(heap->stackName)));
    return found.value != nullptr ? jsStringOf(*found.value) : nullptr;
}

void jsSetStack(JsHeap* heap, JsObject* object, JsString* stack) {
    jsDefineOwn(heap, object, jsKeyName(jsSymbolName(heap->stackName)), jsCellValue(stack), JsPropertyFlag_Hidden);
}

void jsSetLocation(JsHeap* heap, JsObject* error, const JsString* PR_NULLABLE name, uint32_t line) {
    if (name == nullptr)
        return;
    PrTextBuffer text = {};
    prTextBufferAppendU64(&text, line, 10);
    prTextBufferAppendChar(&text, ':');
    prTextBufferAppend(&text, jsStringView(name));
    jsDefineOwn(heap, error, jsKeyName(jsSymbolName(heap->locationName)),
        jsCellValue(jsStringFromText(heap, prTextBufferView(&text))), JsPropertyFlag_Hidden);
    prTextBufferReset(&text);
}

const JsString* PR_NULLABLE jsLocation(JsHeap* heap, const JsObject* error) {
    JsProperty found = jsFindOwn(heap, const_cast<JsObject*>(error), jsKeyName(jsSymbolName(heap->locationName)));
    return found.value != nullptr ? jsStringOf(*found.value) : nullptr;
}

bool jsThrowAt(JsRealm* realm, PrJsErrorKind kind, PrStringView message, const JsString* PR_NULLABLE name, uint32_t line) {
    JsHeap* heap = realm->heap;
    bool ok = jsThrow(realm, kind, message);
    JsObject* error = jsObjectOf(heap->exception);
    if (error == nullptr || name == nullptr)
        return ok;
    // The source that the error is in is its stack's innermost frame, inside the frames that ran it.
    PrTextBuffer header = {};
    appendErrorHeader(heap, error, &header);
    prTextBufferAppend(&header, "\n    at ");
    prTextBufferAppend(&header, jsStringView(name));
    prTextBufferAppendChar(&header, ':');
    prTextBufferAppendU64(&header, line, 10);
    jsDefineStack(heap, error, prTextBufferView(&header), nullptr);
    prTextBufferReset(&header);
    jsSetLocation(heap, error, name, line);
    heap->pendingStack = nullptr;
    heap->pendingStackFrame = nullptr;
    return ok;
}

bool jsThrowSourceError(JsRealm* realm, JsSourceError* error, const JsString* PR_NULLABLE name) {
    PrRawString message = prRawStringCopy(prRawStringView(&error->message));
    prRawStringAppend(&message, " (line ");
    prRawStringAppendU64(&message, error->line, 10);
    prRawStringAppend(&message, ")");
    jsThrowAt(realm, error->kind, prRawStringView(&message), name, error->line);
    prRawStringReset(&message);
    jsSourceErrorReset(error);
    return false;
}

bool jsHasErrorData(JsHeap* heap, const JsObject* object) {
    return object->objectClass == JsObjectClass_Error || jsObjectStack(heap, object) != nullptr;
}

bool jsThrowValue(JsHeap* heap, PrJsValue value) {
    heap->exception = value;
    heap->hasException = true;
    // An error that waits for its frame's raise to name its instruction waits no more once anything else is thrown, as
    // its frame may have ended, and its stack named where it was made.
    heap->pendingStack = nullptr;
    heap->pendingStackFrame = nullptr;
    return false;
}

bool jsAskInterrupt(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    heap->interruptCountdown = kInterruptInterval;
    if (!heap->interruptFn(heap->interruptContext))
        return true;
    return jsTerminate(realm);
}

bool jsTerminate(JsRealm* realm) {
    jsThrow(realm, PrJsErrorKind_Error, "the script was interrupted");
    realm->heap->terminating = true;
    return false;
}

// ---------------------------------------------------------------------------------------------------------------------
// Conversions

bool jsToBoolean(PrJsValue value) {
    if (value.bits == kJsTrueBits)
        return true;
    if (value.bits == kJsFalseBits || jsIsNullish(value) || jsIsHole(value))
        return false;
    if (jsIsNumber(value)) {
        double number = jsNumberOf(value);
        return number != 0 && number == number;
    }
    if (const JsString* string = jsStringOf(value))
        return string->length != 0;
    if (const JsObject* object = jsObjectOf(value))
        return !object->htmlDda;
    // A BigInt cell is never zero.
    return !jsBigIntIsZero(value);
}

bool jsToNumber(JsRealm* realm, PrJsValue value, double* out) {
    if (jsIsNumber(value)) {
        *out = jsNumberOf(value);
        return true;
    }
    if (jsSymbolOf(value) != nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "cannot convert a symbol to a number");
    if (jsIsBigInt(value))
        return jsThrow(realm, PrJsErrorKind_TypeError, "cannot convert a BigInt to a number, use Number() instead");
    if (jsIsUndefined(value) || jsIsHole(value)) {
        *out = kPrF64Nan;
        return true;
    }
    if (jsIsNull(value) || value.bits == kJsFalseBits) {
        *out = 0;
        return true;
    }
    if (value.bits == kJsTrueBits) {
        *out = 1;
        return true;
    }
    if (const JsString* string = jsStringOf(value)) {
        *out = jsStringToNumber(string);
        return true;
    }
    PrJsValue primitive = kJsUndefined;
    if (!jsToPrimitive(realm, value, PrJsPreferredType_Number, &primitive))
        return false;
    return jsToNumber(realm, primitive, out);
}

bool jsToString(JsRealm* realm, PrJsValue value, JsString* PR_NULLABLE* PR_NONNULL out) {
    JsHeap* heap = realm->heap;
    if (JsString* string = jsStringOf(value)) {
        *out = string;
        return true;
    }
    if (jsSymbolOf(value) != nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "cannot convert a symbol to a string");
    if (jsIsNumber(value)) {
        *out = jsNumberToString(heap, jsNumberOf(value));
        return true;
    }
    if (jsIsUndefined(value) || jsIsHole(value)) {
        *out = literal(heap, "undefined");
        return true;
    }
    if (jsIsNull(value)) {
        *out = literal(heap, "null");
        return true;
    }
    if (jsIsBool(value)) {
        *out = literal(heap, value.bits == kJsTrueBits ? "true" : "false");
        return true;
    }
    if (jsIsBigInt(value)) {
        *out = jsBigIntToString(realm, value, 10);
        return *out != nullptr;
    }
    PrJsValue primitive = kJsUndefined;
    if (!jsToPrimitive(realm, value, PrJsPreferredType_String, &primitive))
        return false;
    return jsToString(realm, primitive, out);
}

bool jsToObject(JsRealm* realm, PrJsValue value, JsObject* PR_NULLABLE* PR_NONNULL out) {
    if (JsObject* object = jsObjectOf(value)) {
        *out = object;
        return true;
    }
    if (jsIsNullish(value) || jsIsHole(value))
        return jsThrow(realm, PrJsErrorKind_TypeError, "cannot convert undefined or null to an object");
    JsObjectClass objectClass = JsObjectClass_Boolean;
    if (jsStringOf(value) != nullptr)
        objectClass = JsObjectClass_String;
    else if (jsIsNumber(value))
        objectClass = JsObjectClass_Number;
    else if (jsSymbolOf(value) != nullptr)
        objectClass = JsObjectClass_Symbol;
    else if (jsIsBigInt(value))
        objectClass = JsObjectClass_BigInt;
    JsInternalObject* object = jsObjectCreateAs<JsInternalObject>(realm->heap, prototypeOf(realm, value), objectClass);
    object->primitive = value;
    if (const JsString* string = jsStringOf(value))
        jsDefineOwn(realm->heap, object, jsKeyName(realm->heap->nameLength), jsNumber(string->length), 0);
    *out = object;
    return true;
}

bool jsToPrimitive(JsRealm* realm, PrJsValue value, PrJsPreferredType hint, PrJsValue* out) {
    if (jsObjectOf(value) == nullptr) {
        *out = value;
        return true;
    }
    // An object's Symbol.toPrimitive (ecma262/#sec-symbol.toprimitive) decides first, given the hint's name.
    JsHeap* heap = realm->heap;
    PrJsValue exotic = kJsUndefined;
    if (!jsGetMethod(realm, value, jsWellKnownKey(heap, JsWellKnown_ToPrimitive), &exotic))
        return false;
    if (!jsIsUndefined(exotic)) {
        const char* names[] = {"default", "number", "string"};
        PrJsValue name = jsCellValue(literal(heap, names[hint]));
        if (!jsCall(realm, exotic, value, &name, 1, out))
            return false;
        if (jsObjectOf(*out) != nullptr)
            return jsThrow(realm, PrJsErrorKind_TypeError, "Symbol.toPrimitive returned an object");
        return true;
    }
    return jsOrdinaryToPrimitive(realm, value, hint == PrJsPreferredType_String, out);
}

bool jsToNumeric(JsRealm* realm, PrJsValue value, PrJsValue* out) {
    PrJsValue primitive = value;
    if (jsObjectOf(value) != nullptr && !jsToPrimitive(realm, value, PrJsPreferredType_Number, &primitive))
        return false;
    return primitiveToNumeric(realm, primitive, out);
}

bool jsOrdinaryToPrimitive(JsRealm* realm, PrJsValue object, bool preferString, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    uint32_t order[2] = {heap->nameValueOf, heap->nameToString};
    if (preferString) {
        order[0] = heap->nameToString;
        order[1] = heap->nameValueOf;
    }
    for (uint32_t name : order) {
        PrJsValue method = kJsUndefined;
        if (!jsGet(realm, object, jsKeyName(name), &method))
            return false;
        JsObject* function = jsObjectOf(method);
        if (function == nullptr || !jsIsCallable(function))
            continue;
        PrJsValue result = kJsUndefined;
        if (!jsCall(realm, method, object, nullptr, 0, &result))
            return false;
        if (jsObjectOf(result) == nullptr) {
            *out = result;
            return true;
        }
    }
    return jsThrow(realm, PrJsErrorKind_TypeError, "cannot convert an object to a primitive value");
}

bool jsGetMethod(JsRealm* realm, PrJsValue value, JsKey key, PrJsValue* out) {
    if (!jsGet(realm, value, key, out))
        return false;
    if (jsIsNullish(*out)) {
        *out = kJsUndefined;
        return true;
    }
    JsObject* function = jsObjectOf(*out);
    if (function == nullptr || !jsIsCallable(function))
        return jsThrow(realm, PrJsErrorKind_TypeError, "a method is not a function");
    return true;
}

bool jsToPropertyKey(JsRealm* realm, PrJsValue value, JsKey* out) {
    if (jsIsNumber(value)) {
        double number = jsNumberOf(value);
        if (number >= 0 && number < 4294967295.0 && double(uint32_t(number)) == number) {
            *out = jsKeyIndex(uint32_t(number));
            return true;
        }
    }
    PrJsValue primitive = value;
    if (jsObjectOf(value) != nullptr && !jsToPrimitive(realm, value, PrJsPreferredType_String, &primitive))
        return false;
    if (const JsSymbol* symbol = jsSymbolOf(primitive)) {
        *out = jsKeyName(jsSymbolName(symbol));
        return true;
    }
    JsString* string = nullptr;
    if (!jsToString(realm, primitive, &string))
        return false;
    *out = jsKeyOf(realm->heap, string);
    return true;
}

bool jsToInt32(JsRealm* realm, PrJsValue value, int32_t* out) {
    double number = 0;
    if (!jsToNumber(realm, value, &number))
        return false;
    *out = toInt32(number);
    return true;
}

double jsToIntegerOrInfinity(double value) {
    if (value != value)
        return 0;
    if (!prF64IsFinite(value))
        return value;
    double truncated = prF64Trunc(value);
    return truncated == 0 ? 0 : truncated;
}

bool jsToIndex(JsRealm* realm, PrJsValue value, double* out) {
    *out = 0;
    if (jsIsUndefined(value))
        return true;
    double number = 0;
    if (!jsToNumber(realm, value, &number))
        return false;
    *out = jsToIntegerOrInfinity(number);
    if (*out < 0 || *out > 9007199254740991.0)
        return jsThrow(realm, PrJsErrorKind_RangeError, "the index is out of range");
    return true;
}

uint32_t jsNumberToUint32(double number) {
    return toUint32(number);
}

// A number's string comes from the heap's cache, if the last number of its hash was the same, which -0 and +0 share.
JsString* jsNumberToString(JsHeap* heap, double value) {
    PrJsValue number = jsNumber(value == 0 ? 0 : value);
    uint64_t mixed = number.bits * 0x9e3779b97f4a7c15ull;
    JsNumberString& entry = heap->numberStrings[mixed >> (64 - 10)];
    static_assert(kJsNumberStrings == 1u << 10);
    if (entry.string != nullptr && entry.bits == number.bits)
        return entry.string;
    entry = {.bits = number.bits, .string = numberToNewString(heap, value)};
    return entry.string;
}

double jsStringToNumber(const JsString* string) {
    PrStringView view = jsTrimText(jsStringView(string), true, true);
    if (view.size == 0)
        return 0;
    // A numeric literal is ASCII.
    for (size_t i = 0; i < view.size; ++i) {
        if (uint8_t(view.data[i]) >= 0x80)
            return kPrF64Nan;
    }
    const char* text = view.data;
    if (view.size > 2 && text[0] == '0' && (text[1] | 0x20) != 'e' && (text[1] < '0' || text[1] > '9') && text[1] != '.') {
        uint32_t radix = (text[1] | 0x20) == 'x' ? 16 : (text[1] | 0x20) == 'o' ? 8 : (text[1] | 0x20) == 'b' ? 2 : 0;
        if (radix == 0)
            return kPrF64Nan;
        double value = 0;
        for (size_t i = 2; i < view.size; ++i) {
            char c = char(text[i] | 0x20);
            uint32_t digit = c >= '0' && c <= '9' ? uint32_t(c - '0') : c >= 'a' && c <= 'f' ? uint32_t(c - 'a' + 10) : 99;
            if (digit >= radix)
                return kPrF64Nan;
            value = value * radix + digit;
        }
        return value;
    }
    bool negative = false;
    size_t at = 0;
    if (text[0] == '+' || text[0] == '-') {
        negative = text[0] == '-';
        at = 1;
    }
    if (PrStringView{text + at, view.size - at} == "Infinity")
        return negative ? -kPrF64Infinity : kPrF64Infinity;
    // Only a decimal literal converts: no other letters than an exponent's.
    for (size_t i = at; i < view.size; ++i) {
        char c = text[i];
        if (!((c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-'))
            return kPrF64Nan;
    }
    double value = 0;
    size_t used = prF64ParsePrefix(view, &value);
    if (used != view.size)
        return kPrF64Nan;
    return value;
}

JsString* jsTypeof(JsHeap* heap, PrJsValue value) {
    if (jsIsUndefined(value) || jsIsHole(value))
        return literal(heap, "undefined");
    if (jsIsNull(value))
        return literal(heap, "object");
    if (jsIsBool(value))
        return literal(heap, "boolean");
    if (jsIsNumber(value))
        return literal(heap, "number");
    if (jsStringOf(value) != nullptr)
        return literal(heap, "string");
    if (jsSymbolOf(value) != nullptr)
        return literal(heap, "symbol");
    if (jsIsBigInt(value))
        return literal(heap, "bigint");
    JsObject* object = jsObjectOf(value);
    if (object != nullptr && object->htmlDda)
        return literal(heap, "undefined");
    return literal(heap, object != nullptr && jsIsCallable(object) ? "function" : "object");
}

bool jsStrictEquals(PrJsValue a, PrJsValue b) {
    if (jsIsNumber(a) && jsIsNumber(b))
        return jsNumberOf(a) == jsNumberOf(b);
    const JsString* x = jsStringOf(a);
    const JsString* y = jsStringOf(b);
    if (x != nullptr && y != nullptr)
        return jsStringEquals(x, y);
    return a.bits == b.bits || (jsBigIntOf(a) != nullptr && jsBigIntEquals(a, b));
}

bool jsSameValue(PrJsValue a, PrJsValue b) {
    if (jsIsNumber(a) && jsIsNumber(b))
        return a.bits == b.bits;
    return jsStrictEquals(a, b);
}

bool jsSameValueZero(PrJsValue a, PrJsValue b) {
    if (jsIsNumber(a) && jsIsNumber(b)) {
        double x = jsNumberOf(a);
        double y = jsNumberOf(b);
        return x == y || (x != x && y != y);
    }
    return jsStrictEquals(a, b);
}

bool jsLooseEquals(JsRealm* realm, PrJsValue a, PrJsValue b, bool* out) {
    // An object with [[IsHTMLDDA]] equals undefined and null (ecma262/#sec-IsHTMLDDA-internal-slot).
    if (jsIsNullish(a) || jsIsNullish(b)) {
        const JsObject* object = jsObjectOf(jsIsNullish(a) ? b : a);
        *out = (jsIsNullish(a) && jsIsNullish(b)) || (object != nullptr && object->htmlDda);
        return true;
    }
    bool aObject = jsObjectOf(a) != nullptr;
    bool bObject = jsObjectOf(b) != nullptr;
    if (aObject && bObject) {
        *out = a.bits == b.bits;
        return true;
    }
    if (jsStringOf(a) != nullptr && jsStringOf(b) != nullptr) {
        *out = jsStringEquals(jsStringOf(a), jsStringOf(b));
        return true;
    }
    if (aObject || bObject) {
        PrJsValue x = a;
        PrJsValue y = b;
        if (aObject && !jsToPrimitive(realm, a, PrJsPreferredType_Default, &x))
            return false;
        if (bObject && !jsToPrimitive(realm, b, PrJsPreferredType_Default, &y))
            return false;
        return jsLooseEquals(realm, x, y, out);
    }
    // A symbol equals only itself, which strict equality would have found.
    if (jsSymbolOf(a) != nullptr || jsSymbolOf(b) != nullptr) {
        *out = a.bits == b.bits;
        return true;
    }
    if (jsIsBigInt(a) || jsIsBigInt(b))
        return looseEqualsBigInt(realm, a, b, out);
    double x = 0;
    double y = 0;
    if (!jsToNumber(realm, a, &x) || !jsToNumber(realm, b, &y))
        return false;
    *out = x == y;
    return true;
}

bool jsGetPrototypeOf(JsRealm* realm, JsObject* object, JsObject* PR_NULLABLE* PR_NONNULL out) {
    if (object->objectClass == JsObjectClass_Proxy)
        return jsProxyGetPrototypeOf(realm, object, out);
    if (object->objectClass == JsObjectClass_Forwarding) {
        JsObject* target = presented(realm, object);
        return target != nullptr && jsGetPrototypeOf(realm, target, out);
    }
    *out = object->proto;
    return true;
}

bool jsSetPrototypeOf(JsRealm* realm, JsObject* object, JsObject* PR_NULLABLE proto, bool* done) {
    if (object->objectClass == JsObjectClass_Proxy)
        return jsProxySetPrototypeOf(realm, object, proto, done);
    if (object->objectClass == JsObjectClass_Forwarding) {
        JsObject* target = presented(realm, object);
        return target != nullptr && jsSetPrototypeOf(realm, target, proto, done);
    }
    // OrdinarySetPrototypeOf (ecma262/#sec-ordinarysetprototypeof): a non-extensible object keeps its prototype, as an
    // immutable prototype exotic object always does, and a chain may not become a cycle, though a proxy in it ends the
    // search, as its own [[GetPrototypeOf]] could answer anything.
    *done = proto == object->proto;
    if (*done || !object->extensible || object->immutablePrototype)
        return true;
    for (JsObject* p = proto; p != nullptr; p = p->proto) {
        if (p == object)
            return true;
        if (p->objectClass == JsObjectClass_Proxy || p->objectClass == JsObjectClass_Forwarding)
            break;
    }
    jsObjectSetProto(realm->heap, object, proto);
    *done = true;
    return true;
}

bool jsIsExtensible(JsRealm* realm, JsObject* object, bool* out) {
    if (object->objectClass == JsObjectClass_Proxy)
        return jsProxyIsExtensible(realm, object, out);
    if (object->objectClass == JsObjectClass_Forwarding) {
        JsObject* target = presented(realm, object);
        return target != nullptr && jsIsExtensible(realm, target, out);
    }
    *out = object->extensible;
    return true;
}

bool jsPreventExtensions(JsRealm* realm, JsObject* object, bool* done) {
    if (object->objectClass == JsObjectClass_Proxy)
        return jsProxyPreventExtensions(realm, object, done);
    if (object->objectClass == JsObjectClass_Forwarding) {
        JsObject* target = presented(realm, object);
        return target != nullptr && jsPreventExtensions(realm, target, done);
    }
    // webidl/#named-properties-object-preventextensions, html/#windowproxy-preventextensions, and a typed array whose
    // length may change (ecma262/#sec-typedarray-preventextensions) A host class's wrapper that stays extensible
    // (PrJsHostClassFlag_KeepsExtensible) refuses as well.
    const PrJsHostClass* hostClass = jsHostClassOf(object);
    if (object->objectClass == JsObjectClass_NamedProperties || (object->objectClass == JsObjectClass_TypedArray &&
            !jsTypedArrayFixedLength(jsAs<JsInternalObject>(object))) ||
            (hostGlobal(object) && (jsAs<JsWrapperObject>(object)->realm->globalFlags & PrJsGlobalFlag_WindowProxy) != 0) ||
            (hostClass != nullptr && (hostClass->flags & PrJsHostClassFlag_KeepsExtensible) != 0)) {
        *done = false;
        return true;
    }
    object->extensible = false;
    *done = true;
    return true;
}

bool jsGetOwnProperty(JsRealm* realm, JsObject* object, JsKey key, JsDescriptor* out) {
    if (object->objectClass == JsObjectClass_Proxy)
        return jsProxyGetOwnProperty(realm, object, key, out);
    if (object->objectClass == JsObjectClass_Forwarding) {
        JsObject* target = presented(realm, object);
        return target != nullptr && jsGetOwnProperty(realm, target, key, out);
    }
    return ordinaryGetOwn(realm, object, key, out);
}

bool jsDefineOwnProperty(JsRealm* realm, JsObject* object, JsKey key, const JsDescriptor& descriptor, bool* done) {
    if (object->objectClass == JsObjectClass_Proxy)
        return jsProxyDefineOwnProperty(realm, object, key, descriptor, done);
    if (object->objectClass == JsObjectClass_Forwarding) {
        JsObject* target = presented(realm, object);
        return target != nullptr && jsDefineOwnProperty(realm, target, key, descriptor, done);
    }
    // webidl/#named-properties-object-defineownproperty
    if (object->objectClass == JsObjectClass_NamedProperties) {
        *done = false;
        return true;
    }
    double number = 0;
    if (typedArrayKey(realm->heap, object, key, &number)) {
        // An element is a writable, enumerable and configurable data property, and only its value changes. An element
        // of an immutable buffer takes only a descriptor that changes nothing
        // (ecma262/#sec-validateandapplypropertydescriptor), whose value is the same value without a conversion.
        *done = false;
        JsInternalObject* array = jsAs<JsInternalObject>(object);
        if (!jsTypedArrayHasIndex(array, number))
            return true;
        if (jsViewImmutable(array)) {
            *done = !(descriptor.has(JsDescriptorField_Configurable) && descriptor.configurable) &&
                !(descriptor.has(JsDescriptorField_Enumerable) && !descriptor.enumerable) && !descriptor.isAccessor() &&
                !(descriptor.has(JsDescriptorField_Writable) && descriptor.writable) &&
                (!descriptor.has(JsDescriptorField_Value) ||
                    jsSameValue(descriptor.value, jsTypedArrayGet(realm->heap, array, number)));
            return true;
        }
        if ((descriptor.has(JsDescriptorField_Configurable) && !descriptor.configurable) ||
                (descriptor.has(JsDescriptorField_Enumerable) && !descriptor.enumerable) || descriptor.isAccessor() ||
                (descriptor.has(JsDescriptorField_Writable) && !descriptor.writable))
            return true;
        *done = true;
        return !descriptor.has(JsDescriptorField_Value) ||
            jsTypedArraySet(realm, jsAs<JsInternalObject>(object), number, descriptor.value);
    }
    return ordinaryDefineOwn(realm, object, key, descriptor, done);
}

bool jsDefinePropertyOrThrow(JsRealm* realm, JsObject* object, JsKey key, const JsDescriptor& descriptor) {
    bool done = false;
    if (!jsDefineOwnProperty(realm, object, key, descriptor, &done))
        return false;
    return done || jsThrow(realm, PrJsErrorKind_TypeError, "cannot define the property");
}

bool jsSetIntegrityLevel(JsRealm* realm, JsObject* object, JsIntegrityLevel level) {
    bool done = false;
    if (!jsPreventExtensions(realm, object, &done))
        return false;
    if (!done)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the object cannot be made non-extensible");
    // A plain object's named properties change together, and the steps below then find them fixed.
    if (level != JsIntegrityLevel_NonExtensible)
        jsObjectFixShape(realm->heap, object, level == JsIntegrityLevel_Frozen);
    RawArray<JsKey> keys{};
    bool ok = level == JsIntegrityLevel_NonExtensible || jsOwnPropertyKeys(realm, object, &keys);
    for (uint32_t i = 0; i < keys.count && ok; ++i) {
        JsDescriptor fixed = {.fields = JsDescriptorField_Configurable};
        if (level == JsIntegrityLevel_Frozen) {
            JsDescriptor current = {};
            ok = jsGetOwnProperty(realm, object, keys.data[i], &current);
            if (!ok || current.fields == 0)
                continue;
            if (!current.isAccessor())
                fixed.fields |= JsDescriptorField_Writable;
        }
        ok = jsDefinePropertyOrThrow(realm, object, keys.data[i], fixed);
    }
    keys.reset();
    return ok;
}

bool jsOwnPropertyKeys(JsRealm* realm, JsObject* object, RawArray<JsKey>* out) {
    uint32_t first = out->count;
    if (!ownPropertyKeys(realm, object, out))
        return false;
    // A symbol key is its symbol's id, which the symbol frees with it: the scope keeps each symbol while the caller
    // runs script with the keys, which may delete the properties that held them.
    for (uint32_t i = first; i < out->count; ++i) {
        JsKey key = out->data[i];
        if (!key.isIndex && jsNameIsSymbol(key.value))
            jsScopeKeep(realm->heap, jsCellValue(jsNameSymbol(realm->heap, key.value)));
    }
    return true;
}

bool jsIsCompatiblePropertyDescriptor(bool extensible, const JsDescriptor& descriptor, const JsDescriptor& current) {
    if (current.fields == 0)
        return extensible;
    if (descriptor.fields == 0 || current.configurable)
        return true;
    if (descriptor.has(JsDescriptorField_Configurable) && descriptor.configurable)
        return false;
    if (descriptor.has(JsDescriptorField_Enumerable) && descriptor.enumerable != current.enumerable)
        return false;
    bool generic = !descriptor.isAccessor() && !descriptor.isData();
    if (!generic && descriptor.isAccessor() != current.isAccessor())
        return false;
    if (current.isAccessor()) {
        return !(descriptor.has(JsDescriptorField_Get) && !jsSameValue(descriptor.get, current.get)) &&
            !(descriptor.has(JsDescriptorField_Set) && !jsSameValue(descriptor.set, current.set));
    }
    if (!current.writable) {
        return !(descriptor.has(JsDescriptorField_Writable) && descriptor.writable) &&
            !(descriptor.has(JsDescriptorField_Value) && !jsSameValue(descriptor.value, current.value));
    }
    return true;
}

bool jsToPropertyDescriptor(JsRealm* realm, PrJsValue value, JsDescriptor* out) {
    JsObject* object = jsObjectOf(value);
    if (object == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "a property descriptor is an object");
    *out = {.value = kJsUndefined, .get = kJsUndefined, .set = kJsUndefined};
    struct Field {
        PrStringView name;
        JsDescriptorFields field;
    };
    const Field fields[] = {
        {"enumerable", JsDescriptorField_Enumerable}, {"configurable", JsDescriptorField_Configurable},
        {"value", JsDescriptorField_Value}, {"writable", JsDescriptorField_Writable},
        {"get", JsDescriptorField_Get}, {"set", JsDescriptorField_Set},
    };
    for (const Field& field : fields) {
        JsKey key = jsKeyOf(realm->heap, jsNameString(realm->heap, jsNameFromText(realm->heap, field.name)));
        bool has = false;
        if (!jsHasProperty(realm, object, key, &has))
            return false;
        if (!has)
            continue;
        PrJsValue v = kJsUndefined;
        if (!jsGet(realm, value, key, &v))
            return false;
        out->fields |= field.field;
        switch (field.field) {
            case JsDescriptorField_Enumerable:
                out->enumerable = jsToBoolean(v);
                break;
            case JsDescriptorField_Configurable:
                out->configurable = jsToBoolean(v);
                break;
            case JsDescriptorField_Writable:
                out->writable = jsToBoolean(v);
                break;
            case JsDescriptorField_Value:
                out->value = v;
                break;
            case JsDescriptorField_Get:
                out->get = v;
                break;
            default:
                out->set = v;
                break;
        }
    }
    const PrJsValue accessors[] = {out->get, out->set};
    for (PrJsValue accessor : accessors) {
        JsObject* function = jsObjectOf(accessor);
        if (!jsIsUndefined(accessor) && (function == nullptr || !jsIsCallable(function)))
            return jsThrow(realm, PrJsErrorKind_TypeError, "a getter or setter is a function");
    }
    if (out->isAccessor() && out->isData())
        return jsThrow(realm, PrJsErrorKind_TypeError, "a descriptor has both a value and an accessor");
    return true;
}

PrJsValue jsFromPropertyDescriptor(JsRealm* realm, const JsDescriptor& descriptor) {
    if (descriptor.fields == 0)
        return kJsUndefined;
    JsObject* object = jsObjectCreate(realm->heap, realm->objectPrototype, JsObjectClass_Plain);
    if (descriptor.has(JsDescriptorField_Value))
        jsDefineNamed(realm, object, "value", descriptor.value, JsPropertyFlag_Default);
    if (descriptor.has(JsDescriptorField_Writable))
        jsDefineNamed(realm, object, "writable", jsBool(descriptor.writable), JsPropertyFlag_Default);
    if (descriptor.has(JsDescriptorField_Get))
        jsDefineNamed(realm, object, "get", descriptor.get, JsPropertyFlag_Default);
    if (descriptor.has(JsDescriptorField_Set))
        jsDefineNamed(realm, object, "set", descriptor.set, JsPropertyFlag_Default);
    if (descriptor.has(JsDescriptorField_Enumerable))
        jsDefineNamed(realm, object, "enumerable", jsBool(descriptor.enumerable), JsPropertyFlag_Default);
    if (descriptor.has(JsDescriptorField_Configurable))
        jsDefineNamed(realm, object, "configurable", jsBool(descriptor.configurable), JsPropertyFlag_Default);
    return jsCellValue(object);
}

bool jsIsArray(JsRealm* realm, PrJsValue value, bool* out) {
    JsObject* object = jsObjectOf(value);
    *out = false;
    while (object != nullptr && object->objectClass == JsObjectClass_Proxy) {
        const JsInternalObject* proxy = jsAs<JsInternalObject>(object);
        if (proxy->home == nullptr)
            return jsThrow(realm, PrJsErrorKind_TypeError, "the proxy is revoked");
        object = proxy->target;
    }
    *out = object != nullptr && object->objectClass == JsObjectClass_Array;
    return true;
}

bool jsOwnKeysFiltered(JsRealm* realm, JsObject* object, JsKeyFilter filter, RawArray<JsKey>* out) {
    RawArray<JsKey> keys{};
    bool ok = jsOwnPropertyKeys(realm, object, &keys);
    for (uint32_t i = 0; i < keys.count && ok; ++i) {
        JsKey key = keys.data[i];
        bool symbol = !key.isIndex && jsNameIsSymbol(key.value);
        if ((filter & (symbol ? JsKeyFilter_Symbols : JsKeyFilter_Strings)) == 0)
            continue;
        if ((filter & JsKeyFilter_Enumerable) != 0) {
            JsDescriptor descriptor = {};
            ok = jsGetOwnProperty(realm, object, key, &descriptor);
            if (!ok || descriptor.fields == 0 || !descriptor.enumerable)
                continue;
        }
        out->push(key);
    }
    keys.reset();
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Properties

bool jsGet(JsRealm* realm, PrJsValue base, JsKey key, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    JsObject* object = jsObjectOf(base);
    if (object == nullptr) {
        if (jsIsNullish(base) || jsIsHole(base)) {
            PrRawString text = prRawStringCopy("cannot read property '");
            PrRawString name = jsKeyText(heap, key);
            prRawStringAppend(&text, prRawStringView(&name));
            prRawStringAppend(&text, jsIsNull(base) ? "' of null" : "' of undefined");
            bool ok = jsThrow(realm, PrJsErrorKind_TypeError, prRawStringView(&text));
            prRawStringReset(&name);
            prRawStringReset(&text);
            return ok;
        }
        if (const JsString* string = jsStringOf(base)) {
            if (key.isIndex && key.value < string->length) {
                *out = jsCellValue(jsStringSlice(heap, string, key.value, key.value + 1));
                return true;
            }
            if (!key.isIndex && key.value == heap->nameLength) {
                *out = jsNumber(string->length);
                return true;
            }
        }
        object = prototypeOf(realm, base);
    }
    return jsGetFrom(realm, object, key, base, out);
}

bool jsGetFrom(JsRealm* realm, JsObject* PR_NULLABLE start, JsKey key, PrJsValue receiver, PrJsValue* out) {
    if (!getFrom(realm, start, key, receiver, out))
        return false;
    // A data property's value is the property's, which script may delete or replace before the caller uses it.
    jsScopeKeep(realm->heap, *out);
    return true;
}

bool jsSet(JsRealm* realm, PrJsValue base, JsKey key, PrJsValue value, bool strict) {
    JsObject* receiver = jsObjectOf(base);
    // A primitive's own properties cannot be set, but a setter on its prototype still runs.
    if (receiver == nullptr && jsIsNullish(base))
        return jsThrow(realm, PrJsErrorKind_TypeError, "cannot set a property of undefined or null");
    return jsSetOn(realm, receiver != nullptr ? receiver : prototypeOf(realm, base), key, value, base, strict);
}

bool jsSetOrdinary(JsRealm* realm, JsObject* PR_NULLABLE start, JsKey key, PrJsValue value, PrJsValue receiver, bool* done) {
    JsHeap* heap = realm->heap;
    *done = false;
    JsObject* target = jsObjectOf(receiver);
    // OrdinarySet (ecma262/#sec-ordinaryset): the property on `start` or its prototypes decides, and a proxy on the way
    // its set trap. A setter runs with the receiver, a read-only property refuses, and a writable one, or none, sets
    // the receiver's own property.
    for (JsObject* o = start; o != nullptr; o = o->proto) {
        if (o->objectClass == JsObjectClass_Proxy)
            return jsProxySet(realm, o, key, value, receiver, done);
        if (o->objectClass == JsObjectClass_Forwarding) {
            JsObject* shown = presented(realm, o);
            return shown != nullptr && jsSetOrdinary(realm, shown, key, value, receiver, done);
        }
        if (isArrayLength(heap, o, key)) {
            if (o != target)
                break;
            if (o->lengthReadOnly)
                return true;
            return setArrayLength(realm, o, value, done);
        }
        // A named property is a writable data property, so a set past it is the receiver's own property.
        PrJsValue named = kJsUndefined;
        if (o != target && namedOwn(realm, o, key, &named))
            break;
        // webidl/#legacy-platform-object-set: a wrapper's named property setter sets any name of the wrapper itself,
        // and otherwise the set ignores its named properties.
        if (o == target && hostNames(o, key) && jsHostClassOf(o)->namedSetFn != nullptr) {
            *done = true;
            return hostNamedSet(realm, o, key, value);
        }
        // webidl/#legacy-platform-object-set: a host collection's setter sets an index of the collection itself, and an
        // index that it holds without a setter refuses.
        if (hostIndexes(o, key)) {
            bool setter = jsHostClassOf(o)->indexSetFn != nullptr;
            if (o == target && setter) {
                *done = true;
                return hostIndexSet(realm, o, key, value);
            }
            PrJsValue indexed = kJsUndefined;
            if (hostIndexed(realm, o, key, &indexed)) {
                if (!setter)
                    return true;
                break;
            }
        }
        double number = 0;
        if (typedArrayKey(heap, o, key, &number)) {
            // TypedArraySetElement (ecma262/#sec-typedarraysetelement) on the array itself, and nothing for another
            // receiver past the array's end. An immutable buffer refuses every numeric key, before any conversion.
            if (jsViewImmutable(jsAs<JsInternalObject>(o)))
                return true;
            if (o == target) {
                *done = true;
                return jsTypedArraySet(realm, jsAs<JsInternalObject>(o), number, value);
            }
            if (!jsTypedArrayHasIndex(jsAs<JsInternalObject>(o), number)) {
                *done = true;
                return true;
            }
            break;
        }
        JsProperty found = jsFindOwn(heap, o, key);
        if (found.value == nullptr) {
            // A String object's code unit is read-only.
            if (found.flags != 0 && o->objectClass == JsObjectClass_String)
                return true;
            continue;
        }
        if ((found.flags & JsPropertyFlag_Accessor) != 0) {
            const JsAccessor* accessor = static_cast<const JsAccessor*>(jsCellOf(*found.value));
            if (jsIsUndefined(accessor->setter))
                return true;
            PrJsValue ignored = kJsUndefined;
            *done = true;
            return jsCall(realm, accessor->setter, receiver, &value, 1, &ignored);
        }
        if ((found.flags & JsPropertyFlag_Writable) == 0)
            return true;
        if (o == target) {
            jsWriteBarrier(o);
            *found.value = value;
            *done = true;
            return true;
        }
        break;
    }
    if (target == nullptr)
        return true;
    // The receiver's own property, which its own [[GetOwnProperty]] and [[DefineOwnProperty]] answer when it is not
    // where the search began, as for a super assignment or Reflect.set (ecma262/#sec-reflect.set) with another
    // receiver, and as for a name that a host wrapper supports, whose named property refuses a set without a named
    // property setter (webidl/#legacy-platform-object-defineownproperty).
    if (target != start || target->objectClass == JsObjectClass_Proxy ||
            target->objectClass == JsObjectClass_Forwarding || hostNames(target, key)) {
        JsDescriptor own = {};
        if (!jsGetOwnProperty(realm, target, key, &own))
            return false;
        if (own.fields != 0) {
            if (own.isAccessor() || !own.writable)
                return true;
            JsDescriptor update = {.fields = JsDescriptorField_Value, .value = value};
            return jsDefineOwnProperty(realm, target, key, update, done);
        }
        JsDescriptor fresh = {
            .fields = JsDescriptorField_Value | JsDescriptorField_Writable | JsDescriptorField_Enumerable |
                JsDescriptorField_Configurable,
            .writable = true,
            .enumerable = true,
            .configurable = true,
            .value = value,
        };
        return jsDefineOwnProperty(realm, target, key, fresh, done);
    }
    // A host collection's index is never an own property of its wrapper.
    if (!target->extensible || hostIndexes(target, key))
        return true;
    if (target->objectClass == JsObjectClass_Array && key.isIndex && key.value >= jsAs<JsArrayObject>(target)->length &&
            target->lengthReadOnly)
        return true;
    jsDefineOwn(heap, target, key, value, JsPropertyFlag_Default);
    *done = true;
    return true;
}

bool jsSetOn(JsRealm* realm, JsObject* PR_NULLABLE start, JsKey key, PrJsValue value, PrJsValue receiver, bool strict) {
    bool done = false;
    if (!jsSetOrdinary(realm, start, key, value, receiver, &done))
        return false;
    if (done || !strict)
        return true;
    if (jsObjectOf(receiver) == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "cannot set a property of a primitive");
    return throwKeyed(realm, "cannot assign to the property '", key);
}

bool jsHasProperty(JsRealm* realm, JsObject* object, JsKey key, bool* out) {
    JsHeap* heap = realm->heap;
    for (JsObject* o = object; o != nullptr; o = o->proto) {
        if (o->objectClass == JsObjectClass_Proxy)
            return jsProxyHas(realm, o, key, out);
        if (o->objectClass == JsObjectClass_Forwarding) {
            JsObject* target = presented(realm, o);
            return target != nullptr && jsHasProperty(realm, target, key, out);
        }
        double number = 0;
        if (typedArrayKey(heap, o, key, &number)) {
            *out = jsTypedArrayHasIndex(jsAs<JsInternalObject>(o), number);
            return true;
        }
        PrJsValue indexed = kJsUndefined;
        if (isArrayLength(heap, o, key) || hostOwn(realm, o, key, &indexed)) {
            *out = true;
            return true;
        }
        JsProperty found = jsFindOwn(heap, o, key);
        if (found.value != nullptr || found.flags != 0) {
            *out = true;
            return true;
        }
    }
    *out = false;
    return true;
}

bool jsDeleteProperty(JsRealm* realm, JsObject* object, JsKey key, bool strict, bool* out) {
    if (object->objectClass == JsObjectClass_Forwarding) {
        JsObject* target = presented(realm, object);
        return target != nullptr && jsDeleteProperty(realm, target, key, strict, out);
    }
    if (object->objectClass == JsObjectClass_Proxy) {
        if (!jsProxyDelete(realm, object, key, out))
            return false;
        return *out || !strict || throwKeyed(realm, "cannot delete the property '", key);
    }
    double number = 0;
    PrJsValue value = kJsUndefined;
    if (typedArrayKey(realm->heap, object, key, &number)) {
        *out = !jsTypedArrayHasIndex(jsAs<JsInternalObject>(object), number);
    } else if (object->objectClass == JsObjectClass_NamedProperties) {
        *out = false;   // webidl/#named-properties-object-delete
    } else if (hostIndexes(object, key)) {
        *out = !hostIndexed(realm, object, key, &value);  // webidl/#legacy-platform-object-delete
    } else if (hostNamed(realm, object, key, &value)) {
        *out = jsHostClassOf(object)->namedDeleteFn != nullptr;
        if (*out && !hostNamedDelete(realm, object, key))
            return false;
    } else {
        *out = !isArrayLength(realm->heap, object, key) && jsDeleteOwn(realm->heap, object, key);
    }
    if (!*out && strict)
        return jsThrow(realm, PrJsErrorKind_TypeError, "cannot delete a non-configurable property");
    return true;
}

bool jsGetNamed(JsRealm* realm, PrJsValue base, PrStringView name, PrJsValue* out) {
    return jsGet(realm, base, jsKeyOf(realm->heap, jsNameString(realm->heap, jsNameFromText(realm->heap, name))), out);
}

void jsDefineNamed(JsRealm* realm, JsObject* object, PrStringView name, PrJsValue value, JsPropertyFlags flags) {
    JsHeap* heap = realm->heap;
    jsDefineOwn(heap, object, jsKeyOf(heap, jsNameString(heap, jsNameFromText(heap, name))), value, flags);
}

// ---------------------------------------------------------------------------------------------------------------------
// Functions

JsFunctionObject* jsFunctionCreate(JsRealm* realm, JsCode* code, JsEnvironment* PR_NULLABLE environment) {
    JsHeap* heap = realm->heap;
    bool generator = (code->flags & JsCodeFlag_Generator) != 0;
    bool async = (code->flags & JsCodeFlag_Async) != 0;
    JsObject* proto = realm->functionPrototype;
    if (generator && async)
        proto = realm->asyncGeneratorFunctionPrototype;
    else if (generator)
        proto = realm->generatorFunctionPrototype;
    else if (async)
        proto = realm->asyncFunctionPrototype;
    JsFunctionObject* function = jsObjectCreateAs<JsFunctionObject>(heap, proto, JsObjectClass_Function);
    function->code = code;
    function->environment = environment;
    function->realm = realm;
    jsDefineOwn(heap, function, jsKeyName(heap->nameLength), jsNumber(code->length), JsPropertyFlag_Configurable);
    PrJsValue name = code->name != kJsNone ? jsCellValue(jsNameString(heap, code->name)) : jsCellValue(literal(heap, ""));
    jsDefineOwn(heap, function, jsKeyName(heap->nameName), name, JsPropertyFlag_Configurable);
    if (legacyReflected(code)) {
        jsDefineOwn(heap, function, jsKeyName(heap->nameCaller), jsCellValue(realm->functionCaller),
            JsPropertyFlag_Accessor);
        jsDefineOwn(heap, function, jsKeyName(heap->nameArguments), jsCellValue(realm->functionArguments),
            JsPropertyFlag_Accessor);
    }
    // A generator function's prototype is its generators', which have no constructor.
    if (generator) {
        JsObject* prototype = jsObjectCreate(heap, async ? realm->asyncGeneratorPrototype : realm->generatorPrototype,
            JsObjectClass_Plain);
        jsDefineOwn(heap, function, jsKeyName(heap->namePrototype), jsCellValue(prototype), JsPropertyFlag_Writable);
        return function;
    }
    // A function that can be constructed has a prototype for its instances; a class's constructor gets its class's.
    if ((code->flags & (JsCodeFlag_Arrow | JsCodeFlag_Method | JsCodeFlag_ClassConstructor | JsCodeFlag_Async)) == 0) {
        JsObject* prototype = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
        jsDefineOwn(heap, prototype, jsKeyName(heap->nameConstructor), jsCellValue(function), JsPropertyFlag_Hidden);
        jsDefineOwn(heap, function, jsKeyName(heap->namePrototype), jsCellValue(prototype), JsPropertyFlag_Writable);
    }
    return function;
}

void jsFunctionLegacyInit(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    JsAccessor** accessors[] = {&realm->functionCaller, &realm->functionArguments};
    const PrStringView names[] = {"get caller", "get arguments"};
    for (uint32_t i = 0; i < countOf(accessors); ++i) {
        JsAccessor* accessor = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
        accessor->getter = jsCellValue(jsNativeCreate(realm, names[i], 0, functionLegacyGet, i));
        accessor->setter = kJsUndefined;
        *accessors[i] = accessor;
    }
}

JsNativeObject* jsNativeCreate(JsRealm* realm, PrStringView name, uint32_t length, JsNativeFn PR_NULLABLE fn, uint32_t magic) {
    JsHeap* heap = realm->heap;
    JsNativeObject* function = jsObjectCreateAs<JsNativeObject>(heap, realm->functionPrototype, JsObjectClass_Native);
    function->native = fn;
    function->magic = magic;
    function->realm = realm;
    jsDefineOwn(heap, function, jsKeyName(heap->nameLength), jsNumber(length), JsPropertyFlag_Configurable);
    jsDefineOwn(heap, function, jsKeyName(heap->nameName), jsCellValue(literal(heap, name)),
        JsPropertyFlag_Configurable);
    return function;
}

bool jsIsConstructor(PrJsValue value) {
    JsObject* function = jsObjectOf(value);
    if (function == nullptr)
        return false;
    // A chain of bound functions is followed to its end, however long.
    while (function->objectClass == JsObjectClass_Bound)
        function = jsAs<JsBoundObject>(function)->target;
    switch (function->objectClass) {
        case JsObjectClass_Function:
            return (jsAs<JsFunctionObject>(function)->code->flags &
                (JsCodeFlag_Arrow | JsCodeFlag_Method | JsCodeFlag_Generator | JsCodeFlag_Async)) == 0;
        case JsObjectClass_Native:
            return function->isConstructor;
        case JsObjectClass_Proxy:
            return (jsAs<JsInternalObject>(function)->magic & JsProxyFlag_Constructor) != 0;
        default:
            return false;
    }
}

bool jsSpeciesConstructor(JsRealm* realm, PrJsValue object, PrJsValue fallback, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    PrJsValue constructor = kJsUndefined;
    *out = fallback;
    if (!jsGet(realm, object, jsKeyName(heap->nameConstructor), &constructor))
        return false;
    if (jsIsUndefined(constructor))
        return true;
    if (jsObjectOf(constructor) == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the object's constructor is not an object");
    PrJsValue species = kJsUndefined;
    if (!jsGet(realm, constructor, jsWellKnownKey(heap, JsWellKnown_Species), &species))
        return false;
    if (jsIsNullish(species))
        return true;
    if (!jsIsConstructor(species))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the constructor's species is not a constructor");
    *out = species;
    return true;
}

bool jsCall(JsRealm* realm, PrJsValue callee, PrJsValue receiver, const PrJsValue* PR_NULLABLE args, uint32_t argc,
        PrJsValue* out) {
    // Script that terminates runs nothing more: a host that calls again, as a dispatch calls its next listener, gets
    // the termination back.
    if (realm->heap->terminating) {
        *out = kJsUndefined;
        return false;
    }
    JsObject* function = jsObjectOf(callee);
    if (function == nullptr || !jsIsCallable(function)) {
        *out = kJsUndefined;
        return jsThrow(realm, PrJsErrorKind_TypeError, "value is not a function");
    }
    if (function->objectClass == JsObjectClass_Function) {
        JsFunctionObject* script = jsAs<JsFunctionObject>(function);
        // [[Call]] (ecma262/#sec-ecmascript-function-objects-call-thisargument-argumentslist) of a class's constructor
        // throws in the constructor's context, an error of its realm.
        if ((script->code->flags & JsCodeFlag_ClassConstructor) != 0)
            return jsThrow(script->realm, PrJsErrorKind_TypeError, "a class's constructor is called without new");
        return callScript(realm, script, receiver, args, argc, kJsUndefined, out);
    }
    if (function->objectClass == JsObjectClass_Native)
        return callNative(realm, jsAs<JsNativeObject>(function), receiver, args, argc, false, kJsUndefined, out);
    if (function->objectClass == JsObjectClass_Proxy)
        return jsProxyCall(realm, function, receiver, args, argc, out);
    // A bound function: its arguments before the call's. A chain of them recurses, as deep as the native stack holds.
    const JsBoundObject* bound = jsAs<JsBoundObject>(function);
    JsHeap* heap = realm->heap;
    uint32_t base = heap->stack.count;
    uint32_t total = bound->elements.count + argc;
    if (!heap->stack.room(total))
        return jsThrow(realm, PrJsErrorKind_RangeError, "Maximum call stack size exceeded");
    pushBound(heap, bound, args, argc);
    bool ok = jsStackLevel(realm,
        [&] { return jsCall(realm, jsCellValue(bound->target), bound->primitive, heap->stack.data + base, total, out); });
    heap->stack.count = base;
    return ok;
}

bool jsConstruct(JsRealm* realm, PrJsValue callee, const PrJsValue* PR_NULLABLE args, uint32_t argc,
        PrJsValue newTarget, PrJsValue* out) {
    if (realm->heap->terminating) {
        *out = kJsUndefined;
        return false;
    }
    if (!jsIsConstructor(callee))
        return jsThrow(realm, PrJsErrorKind_TypeError, "value is not a constructor");
    return construct(realm, callee, args, argc, newTarget, out);
}

bool jsCreateDataProperty(JsRealm* realm, JsObject* object, JsKey key, PrJsValue value) {
    if (object->objectClass == JsObjectClass_Proxy || object->objectClass == JsObjectClass_Forwarding) {
        JsDescriptor descriptor = {
            .fields = JsDescriptorField_Value | JsDescriptorField_Writable | JsDescriptorField_Enumerable |
                JsDescriptorField_Configurable,
            .writable = true,
            .enumerable = true,
            .configurable = true,
            .value = value,
        };
        bool done = false;
        if (!jsDefineOwnProperty(realm, object, key, descriptor, &done))
            return false;
        return done || throwKeyed(realm, "cannot define the property '", key);
    }
    JsProperty found = jsFindOwn(realm->heap, object, key);
    bool exists = found.value != nullptr || found.flags != 0;
    bool past = object->objectClass == JsObjectClass_Array && key.isIndex &&
        key.value >= jsAs<JsArrayObject>(object)->length && object->lengthReadOnly;
    if ((exists && (found.flags & JsPropertyFlag_Configurable) == 0) || (!exists && !object->extensible) || past)
        return jsThrow(realm, PrJsErrorKind_TypeError, "cannot define the property");
    jsDefineOwn(realm->heap, object, key, value, JsPropertyFlag_Default);
    return true;
}

bool jsFunctionRealm(JsRealm* realm, JsObject* function, JsRealm* PR_NONNULL* PR_NONNULL out) {
    for (JsObject* at = function;;) {
        if (at->objectClass == JsObjectClass_Bound) {
            at = jsAs<JsBoundObject>(at)->target;
            continue;
        }
        if (at->objectClass == JsObjectClass_Proxy) {
            const JsInternalObject* proxy = jsAs<JsInternalObject>(at);
            if (proxy->home == nullptr)
                return jsThrow(realm, PrJsErrorKind_TypeError, "the proxy is revoked");
            at = proxy->target;
            continue;
        }
        JsRealm* own = jsObjectRealm(at);
        *out = own != nullptr ? own : realm;
        return true;
    }
}

bool jsConstructorPrototype(JsRealm* realm, JsObject* constructor, JsObject* PR_NULLABLE* PR_NONNULL out) {
    PrJsValue prototype = kJsUndefined;
    if (!jsGet(realm, jsCellValue(constructor), jsKeyName(realm->heap->namePrototype), &prototype))
        return false;
    *out = jsObjectOf(prototype);
    return true;
}

bool jsInitializeFields(JsRealm* realm, JsObject* object, JsFunctionObject* constructor) {
    // The elements are triples, of a key, a value and a JsPropertyKind, which grow only while the class is defined: the
    // private methods and accessors come first, then the fields in order, each a key and an initializer or undefined.
    const RawArray<PrJsValue>& elements = constructor->elements;
    for (uint32_t i = 0; i + 2 < elements.count; i += 3) {
        JsPropertyKind kind = JsPropertyKind(jsNumberOf(elements.data[i + 2]));
        if (kind == JsPropertyKind_Field)
            continue;
        // A setter after its getter, or a getter after its setter, joins the accessor that this initialization added.
        bool fresh = true;
        for (uint32_t k = 0; k < i && fresh; k += 3)
            fresh = elements.data[k] != elements.data[i];
        if (!privateMethodAdd(realm, object, jsKeyOfPrivate(elements.data[i]), elements.data[i + 1], kind, fresh))
            return false;
    }
    for (uint32_t i = 0; i + 2 < elements.count; i += 3) {
        if (JsPropertyKind(jsNumberOf(elements.data[i + 2])) != JsPropertyKind_Field)
            continue;
        // The initializer takes the key, which names its anonymous function.
        PrJsValue initializer = elements.data[i + 1];
        PrJsValue fieldKey = elements.data[i];
        PrJsValue value = kJsUndefined;
        if (!jsIsUndefined(initializer) && !jsCall(realm, initializer, jsCellValue(object), &fieldKey, 1, &value))
            return false;
        JsKey key = {};
        if (!jsToPropertyKey(realm, elements.data[i], &key))
            return false;
        if (jsKeyIsPrivate(realm->heap, key)) {
            if (!privateFieldAdd(realm, object, key, value))
                return false;
        } else if (!jsCreateDataProperty(realm, object, key, value)) {
            return false;
        }
    }
    return true;
}

bool jsPrivateGet(JsRealm* realm, PrJsValue object, JsKey key, PrJsValue* out) {
    JsObject* target = jsObjectOf(object);
    JsProperty found = {};
    if (target != nullptr)
        found = jsFindOwn(realm->heap, target, key);
    if (found.value == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the object has no such private element");
    if ((found.flags & JsPropertyFlag_Accessor) == 0) {
        *out = *found.value;
        return true;
    }
    PrJsValue getter = static_cast<JsAccessor*>(jsCellOf(*found.value))->getter;
    if (jsIsUndefined(getter))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the private accessor has no getter");
    return jsCall(realm, getter, object, nullptr, 0, out);
}

bool jsPrivateSet(JsRealm* realm, PrJsValue object, JsKey key, PrJsValue value) {
    JsObject* target = jsObjectOf(object);
    JsProperty found = {};
    if (target != nullptr)
        found = jsFindOwn(realm->heap, target, key);
    if (found.value == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the object has no such private element");
    if ((found.flags & JsPropertyFlag_Accessor) != 0) {
        PrJsValue setter = static_cast<JsAccessor*>(jsCellOf(*found.value))->setter;
        if (jsIsUndefined(setter))
            return jsThrow(realm, PrJsErrorKind_TypeError, "the private accessor has no setter");
        PrJsValue ignored = kJsUndefined;
        return jsCall(realm, setter, object, &value, 1, &ignored);
    }
    if ((found.flags & JsPropertyFlag_Writable) == 0)
        return jsThrow(realm, PrJsErrorKind_TypeError, "a private method cannot be assigned");
    jsWriteBarrier(target);
    *found.value = value;
    return true;
}

bool jsRunScript(JsRealm* realm, JsCode* code, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    if (jsStackExhausted(heap))
        return jsThrow(realm, PrJsErrorKind_RangeError, "Maximum call stack size exceeded");
    if (!heap->stack.room(code->registerCount))
        return jsThrow(realm, PrJsErrorKind_RangeError, "Maximum call stack size exceeded");
    JsFrame frame = {.realm = realm, .code = code, .base = heap->stack.count};
    heap->stack.count += code->registerCount;
    PrJsValue* r = heap->stack.data + frame.base;
    for (uint32_t i = 0; i < code->registerCount; ++i)
        r[i] = kJsUndefined;
    r[kJsRegisterThis] = jsCellValue(realm->globalThisValue());
    ++heap->depth;
    bool ok = execute(&frame, out);
    --heap->depth;
    heap->stack.count = frame.base;
    return ok;
}

bool jsRunEval(JsRealm* realm, JsCode* code, JsEnvironment* PR_NULLABLE environment, PrJsValue receiver, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    if (jsStackExhausted(heap))
        return jsThrow(realm, PrJsErrorKind_RangeError, "Maximum call stack size exceeded");
    if (!heap->stack.room(code->registerCount))
        return jsThrow(realm, PrJsErrorKind_RangeError, "Maximum call stack size exceeded");
    JsFrame frame = {.realm = realm, .code = code, .environment = environment, .base = heap->stack.count};
    heap->stack.count += code->registerCount;
    PrJsValue* r = heap->stack.data + frame.base;
    for (uint32_t i = 0; i < code->registerCount; ++i)
        r[i] = kJsUndefined;
    r[kJsRegisterThis] = receiver;
    ++heap->depth;
    bool ok = execute(&frame, out);
    --heap->depth;
    heap->stack.count = frame.base;
    return ok;
}

JsCode* PR_NULLABLE jsRunningCode(JsHeap* heap) {
    const JsExecution* execution = innermost(heap);
    return execution != nullptr ? execution->code : nullptr;
}

bool jsGeneratorResume(JsRealm* realm, JsInternalObject* generator, PrJsValue value, uint8_t mode, PrJsValue* out) {
    switch (generator->magic) {
        case JsGeneratorState_Executing:
            return jsThrow(realm, PrJsErrorKind_TypeError, "the generator is already running");
        case JsGeneratorState_SuspendedStart:
            if (mode == JsResume_Next)
                return resumeFrame(realm, generator, value, mode, out);
            // A generator that has not started ends before its body runs.
            generator->magic = JsGeneratorState_Completed;
            generator->elements.reset();
            generator->environment = nullptr;
            [[fallthrough]];
        case JsGeneratorState_Completed:
            if (mode == JsResume_Throw)
                return jsThrowValue(realm->heap, value);
            *out = jsCellValue(jsIterResult(realm, mode == JsResume_Return ? value : kJsUndefined, true));
            return true;
        default:
            return resumeFrame(realm, generator, value, mode, out);
    }
}

bool jsFrameResume(JsRealm* realm, JsInternalObject* generator, PrJsValue value, uint8_t mode, PrJsValue* out,
        bool* suspended, bool* awaiting) {
    return runSuspended(realm, generator, value, JsResume(mode), out, suspended, awaiting);
}

bool jsInstanceOf(JsRealm* realm, PrJsValue value, PrJsValue constructor, bool* out) {
    if (jsObjectOf(constructor) == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the right side of instanceof is not an object");
    PrJsValue handler = kJsUndefined;
    if (!jsGetMethod(realm, constructor, jsWellKnownKey(realm->heap, JsWellKnown_HasInstance), &handler))
        return false;
    if (!jsIsUndefined(handler)) {
        PrJsValue result = kJsUndefined;
        if (!jsCall(realm, handler, constructor, &value, 1, &result))
            return false;
        *out = jsToBoolean(result);
        return true;
    }
    if (!jsIsCallable(jsObjectOf(constructor)))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the right side of instanceof is not callable");
    return jsOrdinaryHasInstance(realm, constructor, value, out);
}

bool jsOrdinaryHasInstance(JsRealm* realm, PrJsValue constructor, PrJsValue value, bool* out) {
    *out = false;
    JsObject* function = jsObjectOf(constructor);
    if (function == nullptr || !jsIsCallable(function))
        return true;
    if (function->objectClass == JsObjectClass_Bound) {
        PrJsValue target = jsCellValue(jsAs<JsBoundObject>(function)->target);
        return jsStackLevel(realm, [&] { return jsInstanceOf(realm, value, target, out); });
    }
    JsObject* object = jsObjectOf(value);
    if (object == nullptr)
        return true;
    PrJsValue prototype = kJsUndefined;
    if (!jsGet(realm, constructor, jsKeyName(realm->heap->namePrototype), &prototype))
        return false;
    JsObject* proto = jsObjectOf(prototype);
    if (proto == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the prototype of the right side of instanceof is not an object");
    JsObject* o = object;
    for (;;) {
        if (!jsGetPrototypeOf(realm, o, &o))
            return false;
        if (o == nullptr)
            return true;
        if (o == proto) {
            *out = true;
            return true;
        }
    }
}

} // namespace pr_impl

