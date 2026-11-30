// ArrayBuffer, the typed arrays and DataView. A view reads and writes its buffer's bytes in the host's order, which is
// little-endian, and a DataView swaps them for a big-endian access. A view asks for its bounds at each access, as a
// resize or a detach may move or drop its buffer's bytes whenever script runs.
//
// ecma262 - https://tc39.es/ecma262/#sec-arraybuffer-objects

#include "js/src/js_typed_array.h"

#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/float16.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/raw_array.h"

#include "js/src/js_bigint.h"
#include "js/src/js_interp.h"
#include "js/src/js_iterator.h"
#include "js/src/js_object.h"
#include "js/src/js_symbol.h"

namespace pr_impl {

namespace {

// The constructors' names and their elements' sizes, by JsElementType.
constexpr PrStringView kTypeNames[] = {
    "Int8Array", "Uint8Array", "Uint8ClampedArray", "Int16Array", "Uint16Array", "Int32Array", "Uint32Array",
    "BigInt64Array", "BigUint64Array", "Float16Array", "Float32Array", "Float64Array",
};
constexpr uint32_t kTypeSizes[] = {1, 1, 1, 2, 2, 4, 4, 8, 8, 2, 4, 8};

static_assert(countOf(kTypeNames) == JsElementType_Count && countOf(kTypeSizes) == JsElementType_Count);

bool result(JsCallInfo* call, PrJsValue value) {
    call->result = value;
    return true;
}

bool resultNumber(JsCallInfo* call, double value) {
    return result(call, jsNumber(value));
}

JsNativeObject* method(JsRealm* realm, JsObject* target, PrStringView name, uint32_t length, JsNativeFn fn,
        uint32_t magic = 0) {
    JsNativeObject* function = jsNativeCreate(realm, name, length, fn, magic);
    jsDefineNamed(realm, target, name, jsCellValue(function), JsPropertyFlag_Hidden);
    return function;
}

void getter(JsRealm* realm, JsObject* target, JsKey key, PrStringView name, JsNativeFn fn, uint32_t magic = 0) {
    JsHeap* heap = realm->heap;
    JsAccessor* accessor = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
    accessor->getter = jsCellValue(jsNativeCreate(realm, name, 0, fn, magic));
    accessor->setter = kJsUndefined;
    jsDefineOwn(heap, target, key, jsCellValue(accessor), JsPropertyFlag_Configurable | JsPropertyFlag_Accessor);
}

void namedGetter(JsRealm* realm, JsObject* target, PrStringView name, JsNativeFn fn, uint32_t magic = 0) {
    PrRawString label = prRawStringCopy("get ");
    prRawStringAppend(&label, name);
    getter(realm, target, jsKeyName(jsNameFromText(realm->heap, name)), prRawStringView(&label), fn, magic);
    prRawStringReset(&label);
}

bool speciesGetter(JsCallInfo* call) {
    return result(call, call->receiver);
}

// ---------------------------------------------------------------------------------------------------------------------
// Buffers and views

JsArrayBuffer* bufferOf(const JsInternalObject* view) {
    return jsAs<JsInternalObject>(view->target)->arrayBuffer;
}

// IsDetachedBuffer (ecma262/#sec-isdetachedbuffer).
bool isDetached(const JsInternalObject* buffer) {
    return buffer->arrayBuffer->detached;
}

// A TypeError for a view that is out of bounds (jsViewOutOfBounds).
bool outOfBoundsError(JsRealm* realm) {
    return jsThrow(realm, PrJsErrorKind_TypeError, "the view's buffer is detached or too short for it");
}

// Sets a buffer's length, reallocating its bytes, of which any new ones are zero.
void resizeBytes(JsHeap* heap, JsArrayBuffer* bytes, size_t byteLength) {
    bytes->data = static_cast<uint8_t*>(prMemoryRealloc(bytes->data, byteLength != 0 ? byteLength : 1));
    if (byteLength > bytes->byteLength)
        prMemZero(bytes->data + bytes->byteLength, byteLength - bytes->byteLength);
    bytes->byteLength = byteLength;
    jsArrayBufferAccount(heap, bytes);
}

// A typed array's element size, and the address of its element `index`.
uint32_t elementSize(const JsInternalObject* array) {
    return kTypeSizes[array->view->type];
}

uint8_t* elementAt(const JsInternalObject* array, size_t index) {
    return bufferOf(array)->data + array->view->byteOffset + index * elementSize(array);
}

// The value of an element's bytes, as GetValueFromBuffer (ecma262/#sec-getvaluefrombuffer) reads them in the platform's
// order.
double readElement(const uint8_t* at, JsElementType type) {
    switch (type) {
        case JsElementType_Int8:
            return double(int8_t(at[0]));
        case JsElementType_Uint8:
        case JsElementType_Uint8Clamped:
            return double(at[0]);
        case JsElementType_Int16: {
            int16_t value = 0;
            prMemCopy(&value, at, sizeof(value));
            return double(value);
        }
        case JsElementType_Uint16: {
            uint16_t value = 0;
            prMemCopy(&value, at, sizeof(value));
            return double(value);
        }
        case JsElementType_Int32: {
            int32_t value = 0;
            prMemCopy(&value, at, sizeof(value));
            return double(value);
        }
        case JsElementType_Uint32: {
            uint32_t value = 0;
            prMemCopy(&value, at, sizeof(value));
            return double(value);
        }
        case JsElementType_Float16: {
            PrFloat16 value = {};
            prMemCopy(&value, at, sizeof(value));
            return double(prFloat16ToFloat(value));
        }
        case JsElementType_Float32: {
            float value = 0;
            prMemCopy(&value, at, sizeof(value));
            return double(value);
        }
        default: {
            double value = 0;
            prMemCopy(&value, at, sizeof(value));
            return value;
        }
    }
}

// ToUint8Clamp (ecma262/#sec-touint8clamp): rounds half to even, and saturates.
uint8_t clampToUint8(double number) {
    if (!(number > 0))
        return 0;
    if (number >= 255)
        return 255;
    double floor = prF64Floor(number);
    if (floor + 0.5 < number)
        return uint8_t(floor + 1);
    if (number < floor + 0.5)
        return uint8_t(floor);
    return uint8_t(floor) % 2 == 0 ? uint8_t(floor) : uint8_t(floor + 1);
}

// Writes a number as an element's bytes, as SetValueInBuffer (ecma262/#sec-setvalueinbuffer) does in the platform's
// order.
void writeElement(uint8_t* at, JsElementType type, double number) {
    switch (type) {
        case JsElementType_Int8:
        case JsElementType_Uint8:
            at[0] = uint8_t(jsNumberToUint32(number));
            break;
        case JsElementType_Uint8Clamped:
            at[0] = clampToUint8(number);
            break;
        case JsElementType_Int16:
        case JsElementType_Uint16: {
            uint16_t value = uint16_t(jsNumberToUint32(number));
            prMemCopy(at, &value, sizeof(value));
            break;
        }
        case JsElementType_Int32:
        case JsElementType_Uint32: {
            uint32_t value = jsNumberToUint32(number);
            prMemCopy(at, &value, sizeof(value));
            break;
        }
        case JsElementType_Float16: {
            PrFloat16 value = prFloat16FromDouble(number);
            prMemCopy(at, &value, sizeof(value));
            break;
        }
        case JsElementType_Float32: {
            float value = float(number);
            prMemCopy(at, &value, sizeof(value));
            break;
        }
        default:
            prMemCopy(at, &number, sizeof(number));
            break;
    }
}

// The value of an element's bytes as the language sees it: a number, or a BigInt for a BigInt type.
PrJsValue loadElement(JsHeap* heap, const uint8_t* at, JsElementType type) {
    if (!jsElementTypeIsBigInt(type))
        return jsNumber(readElement(at, type));
    uint64_t bits = 0;
    prMemCopy(&bits, at, sizeof(bits));
    return type == JsElementType_BigInt64 ? jsBigIntFromInt64(heap, int64_t(bits)) : jsBigIntFromUint64(heap, bits);
}

// Converts a value to an element type's content type: ToBigInt (ecma262/#sec-tobigint) for a BigInt type, and ToNumber
// for the others.
bool toContent(JsRealm* realm, JsElementType type, PrJsValue value, PrJsValue* out) {
    if (jsElementTypeIsBigInt(type))
        return jsToBigInt(realm, value, out);
    double number = 0;
    if (!jsToNumber(realm, value, &number))
        return false;
    *out = jsNumber(number);
    return true;
}

// Writes a value of the element type's content type as the element's bytes. A BigInt is taken modulo 2^64.
void storeElement(uint8_t* at, JsElementType type, PrJsValue content) {
    if (!jsElementTypeIsBigInt(type)) {
        writeElement(at, type, jsNumberOf(content));
        return;
    }
    uint64_t bits = jsBigIntToUint64(content);
    prMemCopy(at, &bits, sizeof(bits));
}

// Returns true if an element of one type copies to another as its bytes: the same type, or two BigInt types, whose
// elements are both 64 bits modulo 2^64.
bool copiesAsBytes(JsElementType from, JsElementType to) {
    return from == to || (jsElementTypeIsBigInt(from) && jsElementTypeIsBigInt(to));
}

// A TypeError if two types' content types differ, which no copy between them converts.
bool sameContent(JsRealm* realm, JsElementType a, JsElementType b) {
    if (jsElementTypeIsBigInt(a) != jsElementTypeIsBigInt(b))
        return jsThrow(realm, PrJsErrorKind_TypeError, "cannot mix BigInt and other typed arrays");
    return true;
}

// %TypedArray%.of (ecma262/#sec-%typedarray%.of).
JsInternalObject* PR_NULLABLE typedArrayOf(PrJsValue value) {
    JsObject* object = jsObjectOf(value);
    return object != nullptr && object->objectClass == JsObjectClass_TypedArray ? jsAs<JsInternalObject>(object) : nullptr;
}

JsInternalObject* PR_NULLABLE bufferObjectOf(PrJsValue value) {
    JsObject* object = jsObjectOf(value);
    return object != nullptr && object->objectClass == JsObjectClass_ArrayBuffer ? jsAs<JsInternalObject>(object) : nullptr;
}

// The value as an ArrayBuffer that is not shared, or as a SharedArrayBuffer if `shared`, or null.
JsInternalObject* PR_NULLABLE bufferOfKind(PrJsValue value, bool shared) {
    JsInternalObject* buffer = bufferObjectOf(value);
    return buffer != nullptr && buffer->arrayBuffer->shared == shared ? buffer : nullptr;
}

// A relative index, as slice and its kin read one: counted from the end if negative, and clamped to the length.
bool relativeIndex(JsRealm* realm, PrJsValue value, size_t length, size_t fallback, size_t* out) {
    if (jsIsUndefined(value)) {
        *out = fallback;
        return true;
    }
    double number = 0;
    if (!jsToNumber(realm, value, &number))
        return false;
    number = jsToIntegerOrInfinity(number);
    double size = double(length);
    if (number < 0)
        number = number + size < 0 ? 0 : number + size;
    *out = size_t(number > size ? size : number);
    return true;
}

// AllocateArrayBuffer (ecma262/#sec-allocatearraybuffer) of %ArrayBuffer%, or of the prototype that `newTarget` gives:
// a resizable buffer if `maxByteLength` is not negative.
bool allocateBuffer(JsRealm* realm, PrJsValue newTarget, double byteLength, double maxByteLength, JsInternalObject** out,
        bool shared = false) {
    bool resizable = maxByteLength >= 0;
    if (resizable && byteLength > maxByteLength)
        return jsThrow(realm, PrJsErrorKind_RangeError, "the buffer's length is past its maximum");
    JsObject* proto = nullptr;
    auto intrinsic = [shared](const JsRealm* r) {
        return shared ? r->sharedArrayBufferPrototype : r->arrayBufferPrototype;
    };
    if (!jsPrototypeFromConstructor(realm, newTarget, intrinsic, &proto))
        return false;
    if (byteLength > double(kJsMaxByteLength) || maxByteLength > double(kJsMaxByteLength))
        return jsThrow(realm, PrJsErrorKind_RangeError, "the buffer is too long");
    if (resizable)
        *out = jsArrayBufferCreateResizable(realm->heap, proto, size_t(byteLength), size_t(maxByteLength));
    else
        *out = jsArrayBufferCreate(realm->heap, proto, size_t(byteLength));
    (*out)->arrayBuffer->shared = shared;
    return true;
}

// How a method uses a typed array: to read it, or to write it too, which its buffer refuses if it is immutable.
enum {
    Access_Read,
    Access_Write,
};
typedef uint8_t Access;

// A TypeError for a write to an immutable buffer.
bool immutableError(JsRealm* realm) {
    return jsThrow(realm, PrJsErrorKind_TypeError, "the buffer is immutable");
}

// ValidateTypedArray (ecma262/#sec-validatetypedarray): the receiver is a typed array that is not out of bounds, and
// whose buffer takes writes if `access` writes. Writes its length.
bool validate(JsRealm* realm, PrJsValue value, JsInternalObject** array, size_t* length, Access access = Access_Read) {
    *array = typedArrayOf(value);
    if (*array == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the receiver is not a typed array");
    if (access == Access_Write && jsViewImmutable(*array))
        return immutableError(realm);
    if (jsViewOutOfBounds(*array))
        return outOfBoundsError(realm);
    *length = jsTypedArrayLength(*array);
    return true;
}

bool callable(JsRealm* realm, PrJsValue value) {
    JsObject* function = jsObjectOf(value);
    if (function == nullptr || !jsIsCallable(function))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the callback is not a function");
    return true;
}

PrJsValue elementValue(JsHeap* heap, const JsInternalObject* array, size_t index) {
    return jsTypedArrayGet(heap, array, double(index));
}

// Set (ecma262/#sec-set-o-p-v-throw) of an index with Throw true, on an object that may be any typed array or another
// object.
bool setIndex(JsRealm* realm, JsInternalObject* object, size_t index, PrJsValue value) {
    if (object->objectClass == JsObjectClass_TypedArray)
        return jsTypedArraySet(realm, object, double(index), value);
    JsKey key = {};
    return jsToPropertyKey(realm, jsNumber(double(index)), &key) && jsSet(realm, jsCellValue(object), key, value, true);
}

bool getIndex(JsRealm* realm, PrJsValue object, size_t index, PrJsValue* out) {
    JsKey key = {};
    return jsToPropertyKey(realm, jsNumber(double(index)), &key) && jsGet(realm, object, key, out);
}

// ---------------------------------------------------------------------------------------------------------------------
// Creating typed arrays

// TypedArrayCreateFromConstructor (ecma262/#sec-typedarraycreatefromconstructor): constructs one with `args`, which
// must be a typed array that validates for `access`, and at least as long as a single argument that is a number asks.
bool createFromConstructor(JsRealm* realm, PrJsValue constructor, const PrJsValue* args, uint32_t argc,
        JsInternalObject** out, Access access = Access_Read) {
    PrJsValue value = kJsUndefined;
    if (!jsConstruct(realm, constructor, args, argc, constructor, &value))
        return false;
    size_t length = 0;
    if (!validate(realm, value, out, &length, access))
        return false;
    if (argc == 1 && jsIsNumber(args[0]) && double(length) < jsNumberOf(args[0]))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the typed array is shorter than asked");
    return true;
}

// TypedArraySpeciesCreate (ecma262/#typedarray-species-create): a typed array of the exemplar's species, or of its own
// type.
bool speciesCreate(JsRealm* realm, JsInternalObject* exemplar, const PrJsValue* args, uint32_t argc, JsInternalObject** out,
        Access access = Access_Read) {
    PrJsValue constructor = kJsUndefined;
    return jsSpeciesConstructor(realm, jsCellValue(exemplar),
        jsCellValue(realm->typedArrayConstructors[exemplar->view->type]), &constructor) &&
        createFromConstructor(realm, constructor, args, argc, out, access);
}

// TypedArrayCreateSameType (ecma262/#sec-typedarray-create-same-type): a typed array of the exemplar's type and
// `length`.
bool createSameType(JsRealm* realm, const JsInternalObject* exemplar, size_t length, JsInternalObject** out) {
    PrJsValue arg = jsNumber(double(length));
    return createFromConstructor(realm, jsCellValue(realm->typedArrayConstructors[exemplar->view->type]), &arg, 1, out);
}

// AllocateTypedArrayBuffer (ecma262/#sec-allocatetypedarraybuffer): gives the typed array a buffer of its own of
// `length` elements.
bool allocateElements(JsRealm* realm, JsInternalObject* array, double length) {
    double byteLength = length * elementSize(array);
    JsInternalObject* buffer = nullptr;
    if (!allocateBuffer(realm, kJsUndefined, byteLength, -1, &buffer))
        return false;
    jsWriteBarrier(array);
    array->target = buffer;
    array->view->byteOffset = 0;
    array->view->length = size_t(length);
    return true;
}

// The constructor of each typed array type, TypedArray (ecma262/#sec-typedarray), by the magic: its JsElementType.
bool typedArrayConstruct(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    JsElementType type = JsElementType(call->callee->magic);
    if (!call->construct)
        return jsThrow(realm, PrJsErrorKind_TypeError, "a typed array's constructor is called without new");
    PrJsValue first = jsArg(call, 0);
    JsObject* firstObject = jsObjectOf(first);
    double length = 0;
    // A length converts before the prototype is read, and an object after.
    if (firstObject == nullptr && !jsToIndex(realm, first, &length))
        return false;
    JsObject* proto = nullptr;
    auto intrinsic = [type](const JsRealm* r) { return r->typedArrayPrototypes[type]; };
    if (!jsPrototypeFromConstructor(realm, call->newTarget, intrinsic, &proto))
        return false;
    JsInternalObject* array = jsViewCreate(heap, proto, JsObjectClass_TypedArray, nullptr,
        {.byteOffset = 0, .length = 0, .type = type});
    call->result = jsCellValue(array);
    if (firstObject == nullptr)
        return allocateElements(realm, array, length);
    if (JsInternalObject* source = typedArrayOf(first)) {
        // InitializeTypedArrayFromTypedArray (ecma262/#sec-initializetypedarrayfromtypedarray).
        if (jsViewOutOfBounds(source))
            return outOfBoundsError(realm);
        if (!sameContent(realm, source->view->type, type))
            return false;
        size_t count = jsTypedArrayLength(source);
        if (!allocateElements(realm, array, double(count)))
            return false;
        if (copiesAsBytes(source->view->type, type)) {
            prMemCopy(elementAt(array, 0), elementAt(source, 0), count * elementSize(array));
        } else {
            for (size_t i = 0; i < count; ++i)
                writeElement(elementAt(array, i), type, readElement(elementAt(source, i), source->view->type));
        }
        return true;
    }
    if (JsInternalObject* buffer = bufferObjectOf(first)) {
        // InitializeTypedArrayFromArrayBuffer (ecma262/#sec-initializetypedarrayfromarraybuffer).
        uint32_t size = kTypeSizes[type];
        double offset = 0;
        if (!jsToIndex(realm, jsArg(call, 1), &offset))
            return false;
        if (prF64Fmod(offset, size) != 0)
            return jsThrow(realm, PrJsErrorKind_RangeError, "the offset is not a multiple of the element size");
        PrJsValue lengthValue = jsArg(call, 2);
        double newLength = 0;
        if (!jsIsUndefined(lengthValue) && !jsToIndex(realm, lengthValue, &newLength))
            return false;
        if (isDetached(buffer))
            return jsThrow(realm, PrJsErrorKind_TypeError, "the buffer is detached");
        double bufferByteLength = double(buffer->arrayBuffer->byteLength);
        if (jsIsUndefined(lengthValue) && buffer->arrayBuffer->resizable) {
            // A typed array of a resizable buffer that names no length tracks the buffer's.
            if (offset > bufferByteLength)
                return jsThrow(realm, PrJsErrorKind_RangeError, "the offset is past the buffer's end");
            jsWriteBarrier(array);
            array->target = buffer;
            array->view->byteOffset = size_t(offset);
            array->view->lengthTracking = true;
            return true;
        }
        double newByteLength = 0;
        if (jsIsUndefined(lengthValue)) {
            if (prF64Fmod(bufferByteLength, size) != 0)
                return jsThrow(realm, PrJsErrorKind_RangeError, "the buffer's length is not a multiple of the element size");
            newByteLength = bufferByteLength - offset;
            if (newByteLength < 0)
                return jsThrow(realm, PrJsErrorKind_RangeError, "the offset is past the buffer's end");
        } else {
            newByteLength = newLength * size;
            if (offset + newByteLength > bufferByteLength)
                return jsThrow(realm, PrJsErrorKind_RangeError, "the typed array runs past the buffer's end");
        }
        jsWriteBarrier(array);
        array->target = buffer;
        array->view->byteOffset = size_t(offset);
        array->view->length = size_t(newByteLength / size);
        return true;
    }
    PrJsValue iteratorMethod = kJsUndefined;
    if (!jsGetMethod(realm, first, jsWellKnownKey(heap, JsWellKnown_Iterator), &iteratorMethod))
        return false;
    if (!jsIsUndefined(iteratorMethod)) {
        // InitializeTypedArrayFromList (ecma262/#sec-initializetypedarrayfromlist), of the values that the iterator
        // gives, which the stack keeps.
        PrJsValue iterator = kJsUndefined;
        if (!jsCall(realm, iteratorMethod, first, nullptr, 0, &iterator))
            return false;
        if (jsObjectOf(iterator) == nullptr)
            return jsThrow(realm, PrJsErrorKind_TypeError, "Symbol.iterator returned what is not an object");
        JsIteratorRecord record = {.iterator = iterator};
        if (!jsGet(realm, iterator, jsKeyName(heap->nameNext), &record.next))
            return false;
        uint32_t base = heap->stack.count;
        bool ok = true;
        // Each value is the stack's once pushed, which the scope then keeps no longer.
        uint32_t mark = heap->scope.count;
        for (;; jsScopeRestore(heap, mark)) {
            PrJsValue value = kJsUndefined;
            bool done = false;
            ok = jsIteratorStep(realm, record, &value, &done);
            if (!ok || done)
                break;
            if (!heap->stack.room(1)) {
                ok = jsThrow(realm, PrJsErrorKind_RangeError, "the iterable is too long");
                break;
            }
            heap->stack.push(value);
        }
        size_t count = heap->stack.count - base;
        ok = ok && allocateElements(realm, array, double(count));
        for (size_t i = 0; ok && i < count; ++i)
            ok = jsTypedArraySet(realm, array, double(i), heap->stack.data[base + i]);
        heap->stack.count = base;
        return ok;
    }
    // InitializeTypedArrayFromArrayLike (ecma262/#sec-initializetypedarrayfromarraylike).
    PrJsValue lengthValue = kJsUndefined;
    double count = 0;
    if (!jsGet(realm, first, jsKeyName(heap->nameLength), &lengthValue) || !jsToNumber(realm, lengthValue, &count))
        return false;
    count = jsToIntegerOrInfinity(count);
    count = count < 0 ? 0 : count;
    if (!allocateElements(realm, array, count))
        return false;
    for (size_t i = 0; i < size_t(count); ++i) {
        PrJsValue value = kJsUndefined;
        if (!getIndex(realm, first, i, &value) || !jsTypedArraySet(realm, array, double(i), value))
            return false;
    }
    return true;
}

// TypedArray (ecma262/#sec-%typedarray%). %TypedArray% itself, which no script constructs.
bool abstractConstruct(JsCallInfo* call) {
    return jsThrow(call->realm, PrJsErrorKind_TypeError, "%TypedArray% is abstract");
}

// %TypedArray%.from(source, mapfn, thisArg) (ecma262/#sec-%typedarray%.from).
bool typedArrayFrom(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    PrJsValue constructor = call->receiver;
    if (!jsIsConstructor(constructor))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the receiver is not a constructor");
    PrJsValue mapper = jsArg(call, 1);
    bool mapping = !jsIsUndefined(mapper);
    if (mapping && !callable(realm, mapper))
        return false;
    PrJsValue source = jsArg(call, 0);
    PrJsValue iteratorMethod = kJsUndefined;
    if (!jsGetMethod(realm, source, jsWellKnownKey(heap, JsWellKnown_Iterator), &iteratorMethod))
        return false;
    uint32_t base = heap->stack.count;
    PrJsValue arrayLike = kJsUndefined;
    size_t length = 0;
    bool ok = true;
    if (!jsIsUndefined(iteratorMethod)) {
        PrJsValue iterator = kJsUndefined;
        if (!jsCall(realm, iteratorMethod, source, nullptr, 0, &iterator))
            return false;
        if (jsObjectOf(iterator) == nullptr)
            return jsThrow(realm, PrJsErrorKind_TypeError, "Symbol.iterator returned what is not an object");
        JsIteratorRecord record = {.iterator = iterator};
        if (!jsGet(realm, iterator, jsKeyName(heap->nameNext), &record.next))
            return false;
        // Each value is the stack's once pushed, which the scope then keeps no longer.
        uint32_t mark = heap->scope.count;
        for (;; jsScopeRestore(heap, mark)) {
            PrJsValue value = kJsUndefined;
            bool done = false;
            ok = jsIteratorStep(realm, record, &value, &done);
            if (!ok || done)
                break;
            if (!heap->stack.room(1)) {
                ok = jsThrow(realm, PrJsErrorKind_RangeError, "the iterable is too long");
                break;
            }
            heap->stack.push(value);
        }
        length = heap->stack.count - base;
    } else {
        JsObject* object = nullptr;
        PrJsValue lengthValue = kJsUndefined;
        double count = 0;
        ok = jsToObject(realm, source, &object) &&
            jsGet(realm, jsCellValue(object), jsKeyName(heap->nameLength), &lengthValue) &&
            jsToNumber(realm, lengthValue, &count);
        if (ok) {
            arrayLike = jsCellValue(object);
            // ToLength (ecma262/#sec-tolength), which a constructor then refuses past its own limit.
            count = jsToIntegerOrInfinity(count);
            length = count < 0 ? 0 : count > 9007199254740991.0 ? size_t(9007199254740991.0) : size_t(count);
        }
    }
    JsInternalObject* target = nullptr;
    PrJsValue lengthArg = jsNumber(double(length));
    ok = ok && createFromConstructor(realm, constructor, &lengthArg, 1, &target, Access_Write);
    for (size_t i = 0; ok && i < length; ++i) {
        PrJsValue value = kJsUndefined;
        if (jsIsUndefined(arrayLike))
            value = heap->stack.data[base + i];
        else
            ok = getIndex(realm, arrayLike, i, &value);
        if (ok && mapping) {
            PrJsValue args[2] = {value, jsNumber(double(i))};
            ok = jsCall(realm, mapper, jsArg(call, 2), args, 2, &value);
        }
        ok = ok && setIndex(realm, target, i, value);
    }
    heap->stack.count = base;
    if (ok)
        call->result = jsCellValue(target);
    return ok;
}

// %TypedArray%.of(...items) (ecma262/#sec-%typedarray%.of).
bool typedArrayOf(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    if (!jsIsConstructor(call->receiver))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the receiver is not a constructor");
    JsInternalObject* target = nullptr;
    PrJsValue lengthArg = jsNumber(call->argc);
    if (!createFromConstructor(realm, call->receiver, &lengthArg, 1, &target, Access_Write))
        return false;
    for (uint32_t i = 0; i < call->argc; ++i) {
        if (!setIndex(realm, target, i, call->args[i]))
            return false;
    }
    return result(call, jsCellValue(target));
}

// ---------------------------------------------------------------------------------------------------------------------
// %TypedArray%.prototype's accessors

// The receiver, which RequireInternalSlot (ecma262/#sec-requireinternalslot) asks for its [[TypedArrayName]].
bool thisTypedArray(JsCallInfo* call, JsInternalObject** out) {
    *out = typedArrayOf(call->receiver);
    if (*out == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not a typed array");
    return true;
}

// get %TypedArray%.prototype.buffer (ecma262/#sec-get-%typedarray%.prototype.buffer).
bool typedArrayBuffer(JsCallInfo* call) {
    JsInternalObject* array = nullptr;
    return thisTypedArray(call, &array) && result(call, jsCellValue(array->target));
}

// get %TypedArray%.prototype.byteLength (ecma262/#sec-get-%typedarray%.prototype.bytelength), byteOffset
// (ecma262/#sec-get-%typedarray%.prototype.byteoffset) and length (ecma262/#sec-get-%typedarray%.prototype.length), by
// the magic: 0 to 2. Each is 0 while the typed array is out of bounds.
bool typedArraySize(JsCallInfo* call) {
    JsInternalObject* array = nullptr;
    if (!thisTypedArray(call, &array))
        return false;
    switch (call->callee->magic) {
        case 0:
            return resultNumber(call, double(jsViewByteLength(array)));
        case 1:
            return resultNumber(call, jsViewOutOfBounds(array) ? 0 : double(array->view->byteOffset));
        default:
            return resultNumber(call, double(jsTypedArrayLength(array)));
    }
}

// get %TypedArray%.prototype[%Symbol.toStringTag%] (ecma262/#sec-get-%typedarray%.prototype-%symbol.tostringtag%).
bool typedArrayToStringTag(JsCallInfo* call) {
    JsInternalObject* array = typedArrayOf(call->receiver);
    if (array == nullptr)
        return result(call, kJsUndefined);
    return result(call, jsCellValue(jsStringFromText(call->heap, kTypeNames[array->view->type])));
}

// ---------------------------------------------------------------------------------------------------------------------
// %TypedArray%.prototype's methods

// %TypedArray%.prototype.at (ecma262/#sec-%typedarray%.prototype.at).
bool typedArrayAt(JsCallInfo* call) {
    JsInternalObject* array = nullptr;
    size_t length = 0;
    double relative = 0;
    if (!validate(call->realm, call->receiver, &array, &length) || !jsToNumber(call->realm, jsArg(call, 0), &relative))
        return false;
    relative = jsToIntegerOrInfinity(relative);
    double k = relative >= 0 ? relative : double(length) + relative;
    if (k < 0 || k >= double(length))
        return result(call, kJsUndefined);
    return result(call, jsTypedArrayGet(call->heap, array, k));
}

// %TypedArray%.prototype.copyWithin (ecma262/#sec-%typedarray%.prototype.copywithin).
bool typedArrayCopyWithin(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    size_t length = 0;
    size_t to = 0;
    size_t from = 0;
    size_t final = 0;
    if (!validate(realm, call->receiver, &array, &length, Access_Write) ||
            !relativeIndex(realm, jsArg(call, 0), length, 0, &to) || !relativeIndex(realm, jsArg(call, 1), length, 0, &from) ||
            !relativeIndex(realm, jsArg(call, 2), length, length, &final))
        return false;
    size_t count = final > from ? final - from : 0;
    if (count > length - to)
        count = length - to;
    if (count > 0) {
        if (jsViewOutOfBounds(array))
            return outOfBoundsError(realm);
        // A conversion may have shortened the array, which then copies only the elements that both ranges still hold.
        size_t current = jsTypedArrayLength(array);
        size_t reach = from > to ? from : to;
        count = reach >= current ? 0 : (count < current - reach ? count : current - reach);
        if (count != 0)
            prMemMove(elementAt(array, to), elementAt(array, from), count * elementSize(array));
    }
    return result(call, call->receiver);
}

// %TypedArray%.prototype.every (ecma262/#sec-%typedarray%.prototype.every), %TypedArray%.prototype.some
// (ecma262/#sec-%typedarray%.prototype.some), %TypedArray%.prototype.find (ecma262/#sec-%typedarray%.prototype.find),
// %TypedArray%.prototype.findIndex (ecma262/#sec-%typedarray%.prototype.findindex), %TypedArray%.prototype.findLast
// (ecma262/#sec-%typedarray%.prototype.findlast), %TypedArray%.prototype.findLastIndex
// (ecma262/#sec-%typedarray%.prototype.findlastindex) and %TypedArray%.prototype.forEach
// (ecma262/#sec-%typedarray%.prototype.foreach). The iteration methods, which call the callback with each element, its
// index and the array: every, some, find, findIndex, findLast, findLastIndex and forEach, by the magic: 0 to 6.
bool typedArrayIterate(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    size_t length = 0;
    PrJsValue callback = jsArg(call, 0);
    if (!validate(realm, call->receiver, &array, &length) || !callable(realm, callback))
        return false;
    uint32_t kind = call->callee->magic;
    bool backward = kind == 4 || kind == 5;
    for (size_t step = 0; step < length; ++step) {
        size_t k = backward ? length - 1 - step : step;
        PrJsValue value = elementValue(call->heap, array, k);
        PrJsValue args[3] = {value, jsNumber(double(k)), call->receiver};
        PrJsValue outcome = kJsUndefined;
        if (!jsCall(realm, callback, jsArg(call, 1), args, 3, &outcome))
            return false;
        bool test = jsToBoolean(outcome);
        switch (kind) {
            case 0:
                if (!test)
                    return result(call, jsBool(false));
                break;
            case 1:
                if (test)
                    return result(call, jsBool(true));
                break;
            case 2:
            case 4:
                if (test)
                    return result(call, value);
                break;
            case 3:
            case 5:
                if (test)
                    return resultNumber(call, double(k));
                break;
            default:
                break;
        }
    }
    switch (kind) {
        case 0:
            return result(call, jsBool(true));
        case 1:
            return result(call, jsBool(false));
        case 3:
        case 5:
            return resultNumber(call, -1);
        default:
            return result(call, kJsUndefined);
    }
}

// %TypedArray%.prototype.fill (ecma262/#sec-%typedarray%.prototype.fill).
bool typedArrayFill(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    size_t length = 0;
    PrJsValue value = kJsUndefined;
    size_t start = 0;
    size_t end = 0;
    if (!validate(realm, call->receiver, &array, &length, Access_Write) ||
            !toContent(realm, array->view->type, jsArg(call, 0), &value) ||
            !relativeIndex(realm, jsArg(call, 1), length, 0, &start) ||
            !relativeIndex(realm, jsArg(call, 2), length, length, &end))
        return false;
    if (jsViewOutOfBounds(array))
        return outOfBoundsError(realm);
    size_t current = jsTypedArrayLength(array);
    if (end > current)
        end = current;
    if (start >= end)
        return result(call, call->receiver);
    // The first element takes the value, and the others its bytes: a byte's in one fill, and wider ones in copies that
    // double what is filled.
    uint8_t* first = elementAt(array, start);
    storeElement(first, array->view->type, value);
    size_t size = elementSize(array);
    size_t total = (end - start) * size;
    if (size == 1) {
        prMemFill(first, first[0], total);
    } else {
        for (size_t filled = size; filled < total; filled *= 2)
            prMemCopy(first + filled, first, filled < total - filled ? filled : total - filled);
    }
    return result(call, call->receiver);
}

// %TypedArray%.prototype.filter (ecma262/#sec-%typedarray%.prototype.filter).
bool typedArrayFilter(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    JsInternalObject* array = nullptr;
    size_t length = 0;
    PrJsValue callback = jsArg(call, 0);
    if (!validate(realm, call->receiver, &array, &length) || !callable(realm, callback))
        return false;
    // The kept values, which the stack keeps while the callback runs.
    uint32_t base = heap->stack.count;
    bool ok = true;
    for (size_t k = 0; ok && k < length; ++k) {
        PrJsValue value = elementValue(call->heap, array, k);
        PrJsValue args[3] = {value, jsNumber(double(k)), call->receiver};
        PrJsValue selected = kJsUndefined;
        ok = jsCall(realm, callback, jsArg(call, 1), args, 3, &selected);
        if (ok && jsToBoolean(selected)) {
            if (!heap->stack.room(1))
                ok = jsThrow(realm, PrJsErrorKind_RangeError, "the typed array is too long to filter");
            else
                heap->stack.push(value);
        }
    }
    size_t count = heap->stack.count - base;
    JsInternalObject* target = nullptr;
    PrJsValue lengthArg = jsNumber(double(count));
    ok = ok && speciesCreate(realm, array, &lengthArg, 1, &target, Access_Write);
    for (size_t n = 0; ok && n < count; ++n)
        ok = setIndex(realm, target, n, heap->stack.data[base + n]);
    heap->stack.count = base;
    if (ok)
        call->result = jsCellValue(target);
    return ok;
}

// The elements between the interrupt checks of a loop over a typed array's elements that runs no script.
constexpr uint32_t kInterruptStride = 4096;

// %TypedArray%.prototype.includes (ecma262/#sec-%typedarray%.prototype.includes), %TypedArray%.prototype.indexOf
// (ecma262/#sec-%typedarray%.prototype.indexof) and %TypedArray%.prototype.lastIndexOf
// (ecma262/#sec-%typedarray%.prototype.lastindexof), by the magic: 0 to 2. An element that the search reads, as a
// BigInt, lives only while it is compared.
bool typedArraySearch(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    size_t length = 0;
    if (!validate(realm, call->receiver, &array, &length))
        return false;
    uint32_t kind = call->callee->magic;
    PrJsValue sought = jsArg(call, 0);
    PrJsValue notFound = kind == 0 ? jsBool(false) : jsNumber(-1);
    if (length == 0)
        return result(call, notFound);
    double n = kind == 2 ? double(length) - 1 : 0;
    if (call->argc > 1) {
        if (!jsToNumber(realm, jsArg(call, 1), &n))
            return false;
        n = jsToIntegerOrInfinity(n);
    }
    if (kind == 2) {
        if (n == -kPrF64Infinity)
            return result(call, notFound);
        double k = n >= 0 ? (n < double(length) - 1 ? n : double(length) - 1) : double(length) + n;
        uint32_t mark = call->heap->scope.count;
        for (uint32_t step = 0; k >= 0; --k, jsScopeRestore(call->heap, mark)) {
            if (++step % kInterruptStride == 0 && !jsCheckInterrupt(realm))
                return false;
            if (jsTypedArrayHasIndex(array, k) && jsStrictEquals(jsTypedArrayGet(call->heap, array, k), sought))
                return resultNumber(call, k);
        }
        return result(call, notFound);
    }
    if (n == kPrF64Infinity)
        return result(call, notFound);
    double k = n >= 0 ? n : (double(length) + n < 0 ? 0 : double(length) + n);
    uint32_t mark = call->heap->scope.count;
    for (uint32_t step = 0; k < double(length); ++k, jsScopeRestore(call->heap, mark)) {
        if (++step % kInterruptStride == 0 && !jsCheckInterrupt(realm))
            return false;
        if (kind == 0) {
            if (jsSameValueZero(jsTypedArrayGet(call->heap, array, k), sought))
                return result(call, jsBool(true));
        } else if (jsTypedArrayHasIndex(array, k) && jsStrictEquals(jsTypedArrayGet(call->heap, array, k), sought)) {
            return resultNumber(call, k);
        }
    }
    return result(call, notFound);
}

// %TypedArray%.prototype.join (ecma262/#sec-%typedarray%.prototype.join) and %TypedArray%.prototype.toLocaleString
// (ecma262/#sec-%typedarray%.prototype.tolocalestring), by the magic: 0 and 1. toLocaleString passes each element the
// locales and the options, as ECMA-402 does (ECMA-402 #sup-array.prototype.tolocalestring).
bool typedArrayJoin(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    JsInternalObject* array = nullptr;
    size_t length = 0;
    if (!validate(realm, call->receiver, &array, &length))
        return false;
    bool locale = call->callee->magic == 1;
    JsString* separator = nullptr;
    if (locale || jsIsUndefined(jsArg(call, 0)))
        separator = jsStringFromText(heap, ",");
    else if (!jsToString(realm, jsArg(call, 0), &separator))
        return false;
    // Each element's string is the text's once appended, which the scope then keeps no longer.
    JsStringBuilder text{};
    uint32_t mark = heap->scope.count;
    for (size_t k = 0; k < length; ++k, jsScopeRestore(heap, mark)) {
        if (k % kInterruptStride == kInterruptStride - 1 && !jsCheckInterrupt(realm)) {
            text.reset();
            return false;
        }
        if (k > 0)
            text.append(separator);
        PrJsValue element = elementValue(call->heap, array, k);
        if (jsIsUndefined(element))
            continue;
        if (locale) {
            PrJsValue method = kJsUndefined;
            PrJsValue args[2] = {jsArg(call, 0), jsArg(call, 1)};
            if (!jsGetNamed(realm, element, "toLocaleString", &method) ||
                    !jsCall(realm, method, element, args, 2, &element)) {
                text.reset();
                return false;
            }
        }
        JsString* string = nullptr;
        if (!jsToString(realm, element, &string)) {
            text.reset();
            return false;
        }
        text.append(string);
    }
    return text.finish(call->realm, &call->result);
}

// %TypedArray%.prototype.map (ecma262/#sec-%typedarray%.prototype.map).
bool typedArrayMap(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    size_t length = 0;
    PrJsValue callback = jsArg(call, 0);
    if (!validate(realm, call->receiver, &array, &length) || !callable(realm, callback))
        return false;
    JsInternalObject* target = nullptr;
    PrJsValue lengthArg = jsNumber(double(length));
    if (!speciesCreate(realm, array, &lengthArg, 1, &target, Access_Write))
        return false;
    call->result = jsCellValue(target);
    for (size_t k = 0; k < length; ++k) {
        PrJsValue args[3] = {elementValue(call->heap, array, k), jsNumber(double(k)), call->receiver};
        PrJsValue mapped = kJsUndefined;
        if (!jsCall(realm, callback, jsArg(call, 1), args, 3, &mapped) || !setIndex(realm, target, k, mapped))
            return false;
    }
    return true;
}

// %TypedArray%.prototype.reduce (ecma262/#sec-%typedarray%.prototype.reduce) and %TypedArray%.prototype.reduceRight
// (ecma262/#sec-%typedarray%.prototype.reduceright), by the magic: 0 and 1.
bool typedArrayReduce(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    size_t length = 0;
    PrJsValue callback = jsArg(call, 0);
    if (!validate(realm, call->receiver, &array, &length) || !callable(realm, callback))
        return false;
    bool backward = call->callee->magic == 1;
    size_t step = 0;
    PrJsValue accumulator = jsArg(call, 1);
    if (call->argc < 2) {
        if (length == 0)
            return jsThrow(realm, PrJsErrorKind_TypeError, "reduce of an empty typed array with no initial value");
        accumulator = elementValue(call->heap, array, backward ? length - 1 : 0);
        step = 1;
    }
    for (; step < length; ++step) {
        size_t k = backward ? length - 1 - step : step;
        PrJsValue args[4] = {accumulator, elementValue(call->heap, array, k), jsNumber(double(k)), call->receiver};
        if (!jsCall(realm, callback, kJsUndefined, args, 4, &accumulator))
            return false;
    }
    return result(call, accumulator);
}

// %TypedArray%.prototype.reverse (ecma262/#sec-%typedarray%.prototype.reverse).
bool typedArrayReverse(JsCallInfo* call) {
    JsInternalObject* array = nullptr;
    size_t length = 0;
    if (!validate(call->realm, call->receiver, &array, &length, Access_Write))
        return false;
    uint32_t size = elementSize(array);
    uint8_t swap[8];
    for (size_t lower = 0, upper = length; lower + 1 < upper; ++lower, --upper) {
        prMemCopy(swap, elementAt(array, lower), size);
        prMemCopy(elementAt(array, lower), elementAt(array, upper - 1), size);
        prMemCopy(elementAt(array, upper - 1), swap, size);
    }
    return result(call, call->receiver);
}

// %TypedArray%.prototype.set(source, offset) (ecma262/#sec-%typedarray%.prototype.set).
bool typedArraySetMethod(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    JsInternalObject* target = nullptr;
    if (!thisTypedArray(call, &target))
        return false;
    if (jsViewImmutable(target))
        return immutableError(realm);
    double offset = 0;
    if (!jsToNumber(realm, jsArg(call, 1), &offset))
        return false;
    offset = jsToIntegerOrInfinity(offset);
    if (offset < 0)
        return jsThrow(realm, PrJsErrorKind_RangeError, "the offset is negative");
    if (jsViewOutOfBounds(target))
        return outOfBoundsError(realm);
    double targetLength = double(jsTypedArrayLength(target));
    if (JsInternalObject* source = typedArrayOf(jsArg(call, 0))) {
        // SetTypedArrayFromTypedArray (ecma262/#sec-settypedarrayfromtypedarray).
        if (jsViewOutOfBounds(source))
            return outOfBoundsError(realm);
        size_t count = jsTypedArrayLength(source);
        if (offset == kPrF64Infinity || double(count) + offset > targetLength)
            return jsThrow(realm, PrJsErrorKind_RangeError, "the source runs past the typed array's end");
        if (!sameContent(realm, source->view->type, target->view->type))
            return false;
        size_t at = size_t(offset);
        if (copiesAsBytes(source->view->type, target->view->type)) {
            prMemMove(elementAt(target, at), elementAt(source, 0), count * elementSize(target));
            return result(call, kJsUndefined);
        }
        // A source that shares the target's buffer is read in full before any element is written.
        RawArray<double> values{};
        values.resize(uint32_t(count));
        for (size_t i = 0; i < count; ++i)
            values.data[i] = readElement(elementAt(source, i), source->view->type);
        for (size_t i = 0; i < count; ++i)
            writeElement(elementAt(target, at + i), target->view->type, values.data[i]);
        values.reset();
        return result(call, kJsUndefined);
    }
    // SetTypedArrayFromArrayLike (ecma262/#sec-settypedarrayfromarraylike).
    JsObject* source = nullptr;
    PrJsValue lengthValue = kJsUndefined;
    double count = 0;
    if (!jsToObject(realm, jsArg(call, 0), &source) ||
            !jsGet(realm, jsCellValue(source), jsKeyName(heap->nameLength), &lengthValue) ||
            !jsToNumber(realm, lengthValue, &count))
        return false;
    count = jsToIntegerOrInfinity(count);
    count = count < 0 ? 0 : count;
    if (offset == kPrF64Infinity || count + offset > targetLength)
        return jsThrow(realm, PrJsErrorKind_RangeError, "the source runs past the typed array's end");
    for (size_t i = 0; i < size_t(count); ++i) {
        PrJsValue value = kJsUndefined;
        if (!getIndex(realm, jsCellValue(source), i, &value) || !jsTypedArraySet(realm, target, offset + double(i), value))
            return false;
    }
    return result(call, kJsUndefined);
}

// %TypedArray%.prototype.slice (ecma262/#sec-%typedarray%.prototype.slice).
bool typedArraySlice(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    size_t length = 0;
    size_t start = 0;
    size_t end = 0;
    if (!validate(realm, call->receiver, &array, &length) || !relativeIndex(realm, jsArg(call, 0), length, 0, &start) ||
            !relativeIndex(realm, jsArg(call, 1), length, length, &end))
        return false;
    size_t count = end > start ? end - start : 0;
    JsInternalObject* target = nullptr;
    PrJsValue lengthArg = jsNumber(double(count));
    if (!speciesCreate(realm, array, &lengthArg, 1, &target, Access_Write))
        return false;
    call->result = jsCellValue(target);
    if (count == 0)
        return true;
    // The species may have shortened the array, which then copies as much as it still holds.
    if (jsViewOutOfBounds(array))
        return outOfBoundsError(realm);
    size_t current = jsTypedArrayLength(array);
    if (end > current)
        end = current;
    count = end > start ? end - start : 0;
    if (target->view->type == array->view->type) {
        // Byte by byte, forward: the species may give a buffer that the array shares.
        size_t size = elementSize(array);
        size_t from = array->view->byteOffset + start * size;
        size_t to = target->view->byteOffset;
        uint8_t* sourceData = bufferOf(array)->data;
        uint8_t* targetData = bufferOf(target)->data;
        for (size_t i = 0; i < count * size; ++i)
            targetData[to + i] = sourceData[from + i];
        return true;
    }
    for (size_t k = start, n = 0; k < end; ++k, ++n) {
        if (!setIndex(realm, target, n, elementValue(call->heap, array, k)))
            return false;
    }
    return true;
}

// Compares two elements as CompareTypedArrayElements (ecma262/#sec-comparetypedarrayelements) does with no comparator:
// BigInts and numbers ascending, -0 before +0, and NaN last.
bool numericLess(PrJsValue a, PrJsValue b) {
    if (jsIsBigInt(a))
        return jsBigIntCompare(a, b) < 0;
    double x = jsNumberOf(a);
    double y = jsNumberOf(b);
    if (prF64IsNan(x))
        return false;
    if (prF64IsNan(y))
        return true;
    if (x != y)
        return x < y;
    return prF64SignBit(x) && !prF64SignBit(y);
}

// Sorts the values with the comparator, or numerically, by a stable merge sort that stops at the first exception.
// `values` and `scratch` are on the stack, which the collector reads.
bool sortValues(JsRealm* realm, PrJsValue comparator, PrJsValue* values, PrJsValue* scratch, size_t count) {
    for (size_t width = 1; width < count; width *= 2) {
        for (size_t left = 0; left < count; left += 2 * width) {
            size_t middle = left + width < count ? left + width : count;
            size_t right = left + 2 * width < count ? left + 2 * width : count;
            size_t i = left;
            size_t j = middle;
            size_t k = left;
            while (i < middle && j < right) {
                bool takeRight = false;
                if (jsIsUndefined(comparator)) {
                    takeRight = numericLess(values[j], values[i]);
                } else {
                    PrJsValue args[2] = {values[j], values[i]};
                    PrJsValue outcome = kJsUndefined;
                    double order = 0;
                    if (!jsCall(realm, comparator, kJsUndefined, args, 2, &outcome) || !jsToNumber(realm, outcome, &order))
                        return false;
                    takeRight = order < 0;
                }
                scratch[k++] = takeRight ? values[j++] : values[i++];
            }
            while (i < middle)
                scratch[k++] = values[i++];
            while (j < right)
                scratch[k++] = values[j++];
            for (size_t m = left; m < right; ++m)
                values[m] = scratch[m];
        }
    }
    return true;
}

// %TypedArray%.prototype.sort (ecma262/#sec-%typedarray%.prototype.sort) and %TypedArray%.prototype.toSorted
// (ecma262/#sec-%typedarray%.prototype.tosorted), by the magic: 0 and 1.
bool typedArraySort(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    PrJsValue comparator = jsArg(call, 0);
    if (!jsIsUndefined(comparator) && !callable(realm, comparator))
        return false;
    JsInternalObject* array = nullptr;
    size_t length = 0;
    bool copy = call->callee->magic == 1;
    if (!validate(realm, call->receiver, &array, &length, copy ? Access_Read : Access_Write))
        return false;
    JsInternalObject* target = array;
    if (copy && !createSameType(realm, array, length, &target))
        return false;
    if (!heap->stack.room(2 * uint64_t(length)))
        return jsThrow(realm, PrJsErrorKind_RangeError, "the typed array is too long to sort");
    uint32_t base = heap->stack.count;
    for (size_t k = 0; k < length; ++k)
        heap->stack.push(elementValue(call->heap, array, k));
    for (size_t k = 0; k < length; ++k)
        heap->stack.push(kJsUndefined);
    PrJsValue* values = heap->stack.data + base;
    bool ok = sortValues(realm, comparator, values, values + length, length);
    // A comparator that detaches the buffer leaves nothing to write: the writes find no elements.
    for (size_t k = 0; ok && k < length; ++k)
        ok = jsTypedArraySet(realm, target, double(k), values[k]);
    heap->stack.count = base;
    if (ok)
        call->result = jsCellValue(target);
    return ok;
}

// %TypedArray%.prototype.subarray (ecma262/#sec-%typedarray%.prototype.subarray).
bool typedArraySubarray(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    if (!thisTypedArray(call, &array))
        return false;
    size_t sourceLength = jsTypedArrayLength(array);
    size_t start = 0;
    if (!relativeIndex(realm, jsArg(call, 0), sourceLength, 0, &start))
        return false;
    double beginByteOffset = double(array->view->byteOffset) + double(start) * elementSize(array);
    PrJsValue args[3] = {jsCellValue(array->target), jsNumber(beginByteOffset), kJsUndefined};
    uint32_t argc = 2;
    // A length-tracking array's subarray to its end tracks the buffer's length too.
    if (!array->view->lengthTracking || !jsIsUndefined(jsArg(call, 1))) {
        size_t end = 0;
        if (!relativeIndex(realm, jsArg(call, 1), sourceLength, sourceLength, &end))
            return false;
        args[2] = jsNumber(double(end > start ? end - start : 0));
        argc = 3;
    }
    JsInternalObject* target = nullptr;
    if (!speciesCreate(realm, array, args, argc, &target))
        return false;
    return result(call, jsCellValue(target));
}

// %TypedArray%.prototype.toReversed (ecma262/#sec-%typedarray%.prototype.toreversed).
bool typedArrayToReversed(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    size_t length = 0;
    JsInternalObject* target = nullptr;
    if (!validate(realm, call->receiver, &array, &length) || !createSameType(realm, array, length, &target))
        return false;
    for (size_t k = 0; k < length; ++k)
        jsTypedArraySet(realm, target, double(k), elementValue(call->heap, array, length - 1 - k));
    return result(call, jsCellValue(target));
}

// %TypedArray%.prototype.with (ecma262/#sec-%typedarray%.prototype.with).
bool typedArrayWith(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* array = nullptr;
    size_t length = 0;
    double relative = 0;
    PrJsValue value = kJsUndefined;
    if (!validate(realm, call->receiver, &array, &length) || !jsToNumber(realm, jsArg(call, 0), &relative))
        return false;
    relative = jsToIntegerOrInfinity(relative);
    double actual = relative >= 0 ? relative : double(length) + relative;
    if (!toContent(realm, array->view->type, jsArg(call, 1), &value))
        return false;
    if (!jsTypedArrayHasIndex(array, actual))
        return jsThrow(realm, PrJsErrorKind_RangeError, "the index is out of range");
    JsInternalObject* target = nullptr;
    if (!createSameType(realm, array, length, &target))
        return false;
    for (size_t k = 0; k < length; ++k) {
        PrJsValue element = double(k) == actual ? value : elementValue(call->heap, array, k);
        if (!jsTypedArraySet(realm, target, double(k), element))
            return false;
    }
    return result(call, jsCellValue(target));
}

// %TypedArray%.prototype.entries (ecma262/#sec-%typedarray%.prototype.entries), %TypedArray%.prototype.keys
// (ecma262/#sec-%typedarray%.prototype.keys) and %TypedArray%.prototype.values
// (ecma262/#sec-%typedarray%.prototype.values), by the magic: the PrJsIterationKind.
bool typedArrayIterator(JsCallInfo* call) {
    JsInternalObject* array = nullptr;
    size_t length = 0;
    if (!validate(call->realm, call->receiver, &array, &length))
        return false;
    JsObject* iterator = jsArrayIteratorCreate(call->realm, array, PrJsIterationKind(call->callee->magic));
    return result(call, jsCellValue(iterator));
}

// ---------------------------------------------------------------------------------------------------------------------
// ArrayBuffer

// ArrayBuffer (ecma262/#sec-arraybuffer-length), whose options' maxByteLength makes it resizable
// (ecma262/#sec-getarraybuffermaxbytelengthoption), and SharedArrayBuffer (ecma262/#sec-sharedarraybuffer-length),
// growable by the same option, by the magic: 1 for a shared one.
bool arrayBufferConstruct(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    bool shared = call->callee->magic == 1;
    if (!call->construct)
        return jsThrow(realm, PrJsErrorKind_TypeError,
            shared ? "SharedArrayBuffer is called without new" : "ArrayBuffer is called without new");
    double byteLength = 0;
    if (!jsToIndex(realm, jsArg(call, 0), &byteLength))
        return false;
    double maxByteLength = -1;
    PrJsValue options = jsArg(call, 1);
    if (jsObjectOf(options) != nullptr) {
        PrJsValue max = kJsUndefined;
        if (!jsGetNamed(realm, options, "maxByteLength", &max))
            return false;
        if (!jsIsUndefined(max) && !jsToIndex(realm, max, &maxByteLength))
            return false;
    }
    JsInternalObject* buffer = nullptr;
    if (!allocateBuffer(realm, call->newTarget, byteLength, maxByteLength, &buffer, shared))
        return false;
    return result(call, jsCellValue(buffer));
}

// ArrayBuffer.isView (ecma262/#sec-arraybuffer.isview).
bool arrayBufferIsView(JsCallInfo* call) {
    JsObject* object = jsObjectOf(jsArg(call, 0));
    bool view = object != nullptr &&
        (object->objectClass == JsObjectClass_TypedArray || object->objectClass == JsObjectClass_DataView);
    return result(call, jsBool(view));
}

// The receiver as an ArrayBuffer that is not shared, or a TypeError.
bool thisBuffer(JsCallInfo* call, JsInternalObject** out) {
    *out = bufferOfKind(call->receiver, false);
    if (*out == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not an ArrayBuffer");
    return true;
}

// The receiver as a SharedArrayBuffer, or a TypeError.
bool thisSharedBuffer(JsCallInfo* call, JsInternalObject** out) {
    *out = bufferOfKind(call->receiver, true);
    if (*out == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not a SharedArrayBuffer");
    return true;
}

// get SharedArrayBuffer.prototype.byteLength (ecma262/#sec-get-sharedarraybuffer.prototype.bytelength), maxByteLength
// (ecma262/#sec-get-sharedarraybuffer.prototype.maxbytelength) and growable
// (ecma262/#sec-get-sharedarraybuffer.prototype.growable), by the magic: 0 to 2.
bool sharedBufferState(JsCallInfo* call) {
    JsInternalObject* buffer = nullptr;
    if (!thisSharedBuffer(call, &buffer))
        return false;
    const JsArrayBuffer* bytes = buffer->arrayBuffer;
    switch (call->callee->magic) {
        case 0:
            return resultNumber(call, double(bytes->byteLength));
        case 1:
            return resultNumber(call, double(bytes->resizable ? bytes->maxByteLength : bytes->byteLength));
        default:
            return result(call, jsBool(bytes->resizable));
    }
}

// SharedArrayBuffer.prototype.grow (ecma262/#sec-sharedarraybuffer.prototype.grow): a growable buffer's new length,
// which is no shorter than it is and no longer than its maximum.
bool sharedBufferGrow(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* buffer = nullptr;
    if (!thisSharedBuffer(call, &buffer))
        return false;
    if (!buffer->arrayBuffer->resizable)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the buffer is not growable");
    double byteLength = 0;
    if (!jsToIndex(realm, jsArg(call, 0), &byteLength))
        return false;
    if (byteLength > double(buffer->arrayBuffer->maxByteLength))
        return jsThrow(realm, PrJsErrorKind_RangeError, "the length is past the buffer's maximum");
    if (byteLength < double(buffer->arrayBuffer->byteLength))
        return jsThrow(realm, PrJsErrorKind_RangeError, "a SharedArrayBuffer cannot shrink");
    resizeBytes(realm->heap, buffer->arrayBuffer, size_t(byteLength));
    return result(call, kJsUndefined);
}

// SharedArrayBuffer.prototype.slice (ecma262/#sec-sharedarraybuffer.prototype.slice): a copy of the bytes from `start`
// to `end` in a new SharedArrayBuffer of the receiver's species.
bool sharedBufferSlice(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* buffer = nullptr;
    if (!thisSharedBuffer(call, &buffer))
        return false;
    size_t length = buffer->arrayBuffer->byteLength;
    size_t first = 0;
    size_t final = 0;
    if (!relativeIndex(realm, jsArg(call, 0), length, 0, &first) ||
            !relativeIndex(realm, jsArg(call, 1), length, length, &final))
        return false;
    size_t count = final > first ? final - first : 0;
    PrJsValue species = kJsUndefined;
    if (!jsSpeciesConstructor(realm, call->receiver, jsCellValue(realm->sharedArrayBufferConstructor), &species))
        return false;
    PrJsValue lengthArg = jsNumber(double(count));
    PrJsValue made = kJsUndefined;
    if (!jsConstruct(realm, species, &lengthArg, 1, species, &made))
        return false;
    JsInternalObject* target = bufferOfKind(made, true);
    if (target == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the species did not make a SharedArrayBuffer");
    if (target == buffer)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the species gave back the same SharedArrayBuffer");
    if (target->arrayBuffer->byteLength < count)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the species made a SharedArrayBuffer that is too short");
    if (count != 0)
        prMemCopy(target->arrayBuffer->data, buffer->arrayBuffer->data + first, count);
    return result(call, made);
}

// get ArrayBuffer.prototype.byteLength (ecma262/#sec-get-arraybuffer.prototype.bytelength).
bool arrayBufferByteLength(JsCallInfo* call) {
    JsInternalObject* buffer = nullptr;
    return thisBuffer(call, &buffer) && resultNumber(call, double(buffer->arrayBuffer->byteLength));
}

// get ArrayBuffer.prototype.maxByteLength (ecma262/#sec-get-arraybuffer.prototype.maxbytelength), resizable
// (ecma262/#sec-get-arraybuffer.prototype.resizable), detached (ecma262/#sec-get-arraybuffer.prototype.detached) and
// immutable (tc39/proposal-immutable-arraybuffer), by the magic: 0 to 3.
bool arrayBufferState(JsCallInfo* call) {
    JsInternalObject* buffer = nullptr;
    if (!thisBuffer(call, &buffer))
        return false;
    const JsArrayBuffer* bytes = buffer->arrayBuffer;
    switch (call->callee->magic) {
        case 0: {
            bool resizable = bytes->resizable && !bytes->detached;
            return resultNumber(call, double(resizable ? bytes->maxByteLength : bytes->byteLength));
        }
        case 1:
            return result(call, jsBool(bytes->resizable));
        case 2:
            return result(call, jsBool(bytes->detached));
        default:
            return result(call, jsBool(bytes->immutable));
    }
}

// ArrayBuffer.prototype.resize (ecma262/#sec-arraybuffer.prototype.resize).
bool arrayBufferResize(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* buffer = nullptr;
    if (!thisBuffer(call, &buffer))
        return false;
    if (!buffer->arrayBuffer->resizable)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the buffer is not resizable");
    double byteLength = 0;
    if (!jsToIndex(realm, jsArg(call, 0), &byteLength))
        return false;
    if (isDetached(buffer))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the buffer is detached");
    if (byteLength > double(buffer->arrayBuffer->maxByteLength))
        return jsThrow(realm, PrJsErrorKind_RangeError, "the length is past the buffer's maximum");
    resizeBytes(realm->heap, buffer->arrayBuffer, size_t(byteLength));
    return result(call, kJsUndefined);
}

// The kinds of buffer that ArrayBufferCopyAndDetach (ecma262/#sec-arraybuffercopyanddetach) makes, by the magic of
// ArrayBuffer.prototype.transfer (ecma262/#sec-arraybuffer.prototype.transfer), transferToFixedLength
// (ecma262/#sec-arraybuffer.prototype.transfertofixedlength) and transferToImmutable
// (tc39/proposal-immutable-arraybuffer).
enum {
    Transfer_PreserveResizability,
    Transfer_FixedLength,
    Transfer_Immutable,
};
typedef uint8_t Transfer;

// ArrayBufferCopyAndDetach, by the magic: a Transfer_. The new buffer takes the bytes, which the detach leaves to it.
bool arrayBufferTransfer(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* buffer = nullptr;
    if (!thisBuffer(call, &buffer))
        return false;
    JsArrayBuffer* bytes = buffer->arrayBuffer;
    double byteLength = double(bytes->byteLength);
    if (!jsIsUndefined(jsArg(call, 0)) && !jsToIndex(realm, jsArg(call, 0), &byteLength))
        return false;
    if (bytes->detached)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the buffer is detached");
    if (bytes->immutable)
        return immutableError(realm);
    bool resizable = call->callee->magic == Transfer_PreserveResizability && bytes->resizable;
    if (bytes->detachKey != nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the buffer's host keeps it from detaching");
    if (resizable && byteLength > double(bytes->maxByteLength))
        return jsThrow(realm, PrJsErrorKind_RangeError, "the length is past the buffer's maximum");
    if (byteLength > double(kJsMaxByteLength))
        return jsThrow(realm, PrJsErrorKind_RangeError, "the buffer is too long");
    JsHeap* heap = call->heap;
    JsInternalObject* moved = nullptr;
    if (resizable)
        moved = jsArrayBufferCreateResizable(heap, realm->arrayBufferPrototype, 0, bytes->maxByteLength);
    else
        moved = jsArrayBufferCreate(heap, realm->arrayBufferPrototype, 0);
    JsArrayBuffer* movedBytes = moved->arrayBuffer;
    prMemoryFree(movedBytes->data);
    movedBytes->data = bytes->data;
    movedBytes->byteLength = bytes->byteLength;
    bytes->data = nullptr;
    jsArrayBufferDetach(buffer);
    resizeBytes(heap, movedBytes, size_t(byteLength));
    movedBytes->immutable = call->callee->magic == Transfer_Immutable;
    return result(call, jsCellValue(moved));
}

// ArrayBuffer.prototype.sliceToImmutable (tc39/proposal-immutable-arraybuffer): an immutable copy of the bytes from
// `start` to `end`, which must all remain after the conversions.
bool arrayBufferSliceToImmutable(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* buffer = nullptr;
    if (!thisBuffer(call, &buffer))
        return false;
    if (isDetached(buffer))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the buffer is detached");
    size_t length = buffer->arrayBuffer->byteLength;
    size_t first = 0;
    size_t final = 0;
    if (!relativeIndex(realm, jsArg(call, 0), length, 0, &first) ||
            !relativeIndex(realm, jsArg(call, 1), length, length, &final))
        return false;
    if (isDetached(buffer))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the buffer is detached");
    if (buffer->arrayBuffer->byteLength < final)
        return jsThrow(realm, PrJsErrorKind_RangeError, "the buffer no longer reaches the end of the slice");
    size_t count = final > first ? final - first : 0;
    JsInternalObject* slice = jsArrayBufferCreate(call->heap, realm->arrayBufferPrototype, count);
    if (count != 0)
        prMemCopy(slice->arrayBuffer->data, buffer->arrayBuffer->data + first, count);
    slice->arrayBuffer->immutable = true;
    return result(call, jsCellValue(slice));
}

// ArrayBuffer.prototype.slice (ecma262/#sec-arraybuffer.prototype.slice).
bool arrayBufferSlice(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* buffer = nullptr;
    if (!thisBuffer(call, &buffer))
        return false;
    if (isDetached(buffer))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the buffer is detached");
    size_t length = buffer->arrayBuffer->byteLength;
    size_t first = 0;
    size_t final = 0;
    if (!relativeIndex(realm, jsArg(call, 0), length, 0, &first) ||
            !relativeIndex(realm, jsArg(call, 1), length, length, &final))
        return false;
    size_t count = final > first ? final - first : 0;
    PrJsValue species = kJsUndefined;
    if (!jsSpeciesConstructor(realm, call->receiver, jsCellValue(realm->arrayBufferConstructor), &species))
        return false;
    PrJsValue lengthArg = jsNumber(double(count));
    PrJsValue made = kJsUndefined;
    if (!jsConstruct(realm, species, &lengthArg, 1, species, &made))
        return false;
    JsInternalObject* target = bufferOfKind(made, false);
    if (target == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the species did not make an ArrayBuffer");
    if (isDetached(target))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the species made a detached ArrayBuffer");
    if (target->arrayBuffer->immutable)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the species made an immutable ArrayBuffer");
    if (target == buffer)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the species gave back the same ArrayBuffer");
    if (target->arrayBuffer->byteLength < count)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the species made an ArrayBuffer that is too short");
    if (isDetached(buffer))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the buffer is detached");
    // The species may have shrunk the buffer, which then gives the bytes that it still holds.
    size_t current = buffer->arrayBuffer->byteLength;
    if (first < current && count > current - first)
        count = current - first;
    if (first < current && count != 0)
        prMemCopy(target->arrayBuffer->data, buffer->arrayBuffer->data + first, count);
    return result(call, made);
}

// ---------------------------------------------------------------------------------------------------------------------
// DataView

// The types that DataView's methods read and write, by the magic of each method's pair.
constexpr JsElementType kViewTypes[] = {
    JsElementType_Int8, JsElementType_Uint8, JsElementType_Int16, JsElementType_Uint16, JsElementType_Int32,
    JsElementType_Uint32, JsElementType_BigInt64, JsElementType_BigUint64, JsElementType_Float16, JsElementType_Float32,
    JsElementType_Float64,
};
constexpr PrStringView kViewTypeNames[] = {
    "Int8", "Uint8", "Int16", "Uint16", "Int32", "Uint32", "BigInt64", "BigUint64", "Float16", "Float32", "Float64",
};

// DataView (ecma262/#sec-dataview-buffer-byteoffset-bytelength).
bool dataViewConstruct(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    if (!call->construct)
        return jsThrow(realm, PrJsErrorKind_TypeError, "DataView is called without new");
    JsInternalObject* buffer = bufferObjectOf(jsArg(call, 0));
    if (buffer == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "a DataView's buffer is not an ArrayBuffer");
    double offset = 0;
    if (!jsToIndex(realm, jsArg(call, 1), &offset))
        return false;
    if (isDetached(buffer))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the buffer is detached");
    double bufferByteLength = double(buffer->arrayBuffer->byteLength);
    if (offset > bufferByteLength)
        return jsThrow(realm, PrJsErrorKind_RangeError, "the offset is past the buffer's end");
    // A view of a resizable buffer that names no length tracks the buffer's.
    bool named = !jsIsUndefined(jsArg(call, 2));
    bool tracking = !named && buffer->arrayBuffer->resizable;
    double viewByteLength = bufferByteLength - offset;
    if (named) {
        if (!jsToIndex(realm, jsArg(call, 2), &viewByteLength))
            return false;
        if (offset + viewByteLength > bufferByteLength)
            return jsThrow(realm, PrJsErrorKind_RangeError, "the view runs past the buffer's end");
    }
    JsObject* proto = nullptr;
    if (!jsPrototypeFromConstructor(realm, call->newTarget, [](const JsRealm* r) { return r->dataViewPrototype; }, &proto))
        return false;
    // Reading the prototype may have detached or shrunk the buffer.
    if (isDetached(buffer))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the buffer is detached");
    bufferByteLength = double(buffer->arrayBuffer->byteLength);
    if (offset > bufferByteLength)
        return jsThrow(realm, PrJsErrorKind_RangeError, "the offset is past the buffer's end");
    if (named && offset + viewByteLength > bufferByteLength)
        return jsThrow(realm, PrJsErrorKind_RangeError, "the view runs past the buffer's end");
    JsBufferView view = {
        .byteOffset = size_t(offset),
        .length = tracking ? 0 : size_t(viewByteLength),
        .type = JsElementType_Uint8,
        .lengthTracking = tracking,
    };
    return result(call, jsCellValue(jsViewCreate(call->heap, proto, JsObjectClass_DataView, buffer, view)));
}

bool thisDataView(JsCallInfo* call, JsInternalObject** out) {
    JsObject* object = jsObjectOf(call->receiver);
    if (object == nullptr || object->objectClass != JsObjectClass_DataView)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not a DataView");
    *out = jsAs<JsInternalObject>(object);
    return true;
}

// get DataView.prototype.buffer (ecma262/#sec-get-dataview.prototype.buffer).
bool dataViewBuffer(JsCallInfo* call) {
    JsInternalObject* view = nullptr;
    return thisDataView(call, &view) && result(call, jsCellValue(view->target));
}

// get DataView.prototype.byteLength (ecma262/#sec-get-dataview.prototype.bytelength) and byteOffset
// (ecma262/#sec-get-dataview.prototype.byteoffset), by the magic: 0 and 1, which are 0 while the view is out of bounds.
bool dataViewSize(JsCallInfo* call) {
    JsInternalObject* view = nullptr;
    if (!thisDataView(call, &view))
        return false;
    if (jsViewOutOfBounds(view))
        return resultNumber(call, 0);
    return resultNumber(call, double(call->callee->magic == 0 ? jsViewByteLength(view) : view->view->byteOffset));
}

// GetViewValue (ecma262/#sec-getviewvalue) and SetViewValue (ecma262/#sec-setviewvalue): the get and set methods, by
// the magic: the index in kViewTypes, plus the count of kViewTypes for a set.
bool dataViewAccess(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* view = nullptr;
    if (!thisDataView(call, &view))
        return false;
    bool set = call->callee->magic >= countOf(kViewTypes);
    if (set && jsViewImmutable(view))
        return immutableError(realm);
    JsElementType type = kViewTypes[call->callee->magic % countOf(kViewTypes)];
    double index = 0;
    PrJsValue value = kJsUndefined;
    if (!jsToIndex(realm, jsArg(call, 0), &index) || (set && !toContent(realm, type, jsArg(call, 1), &value)))
        return false;
    bool littleEndian = jsToBoolean(jsArg(call, set ? 2 : 1));
    if (jsViewOutOfBounds(view))
        return outOfBoundsError(realm);
    uint32_t size = kTypeSizes[type];
    if (index + size > double(jsViewByteLength(view)))
        return jsThrow(realm, PrJsErrorKind_RangeError, "the access runs past the DataView's end");
    uint8_t* at = bufferOf(view)->data + view->view->byteOffset + size_t(index);
    uint8_t bytes[8];
    if (set) {
        storeElement(bytes, type, value);
        for (uint32_t i = 0; i < size; ++i)
            at[i] = littleEndian ? bytes[i] : bytes[size - 1 - i];
        return result(call, kJsUndefined);
    }
    for (uint32_t i = 0; i < size; ++i)
        bytes[i] = littleEndian ? at[i] : at[size - 1 - i];
    return result(call, loadElement(call->heap, bytes, type));
}

// ---------------------------------------------------------------------------------------------------------------------
// Definitions

JsNativeObject* defineConstructor(JsRealm* realm, PrStringView name, uint32_t length, JsNativeFn fn, uint32_t magic,
        JsObject* PR_NULLABLE constructorProto, JsObject* prototypeProto) {
    JsHeap* heap = realm->heap;
    JsObject* prototype = jsObjectCreate(heap, prototypeProto, JsObjectClass_Plain);
    JsNativeObject* constructor = jsNativeCreate(realm, name, length, fn, magic);
    constructor->isConstructor = true;
    if (constructorProto != nullptr)
        jsObjectSetProto(heap, constructor, constructorProto);
    jsDefineOwn(heap, constructor, jsKeyName(heap->namePrototype), jsCellValue(prototype), 0);
    jsDefineOwn(heap, prototype, jsKeyName(heap->nameConstructor), jsCellValue(constructor), JsPropertyFlag_Hidden);
    jsDefineNamed(realm, realm->global, name, jsCellValue(constructor), JsPropertyFlag_Hidden);
    return constructor;
}

JsObject* prototypeOf(JsHeap* heap, JsObject* constructor) {
    return jsObjectOf(*jsFindOwn(heap, constructor, jsKeyName(heap->namePrototype)).value);
}

void defineTag(JsHeap* heap, JsObject* prototype, PrStringView tag) {
    jsDefineOwn(heap, prototype, jsWellKnownKey(heap, JsWellKnown_ToStringTag), jsCellValue(jsStringFromText(heap, tag)),
        JsPropertyFlag_Configurable);
}

void defineArrayBuffer(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    JsNativeObject* constructor = defineConstructor(realm, "ArrayBuffer", 1, arrayBufferConstruct, 0, nullptr,
        realm->objectPrototype);
    JsObject* prototype = prototypeOf(heap, constructor);
    realm->arrayBufferConstructor = constructor;
    realm->arrayBufferPrototype = prototype;
    method(realm, constructor, "isView", 1, arrayBufferIsView);
    getter(realm, constructor, jsWellKnownKey(heap, JsWellKnown_Species), "get [Symbol.species]", speciesGetter);
    namedGetter(realm, prototype, "byteLength", arrayBufferByteLength);
    namedGetter(realm, prototype, "maxByteLength", arrayBufferState, 0);
    namedGetter(realm, prototype, "resizable", arrayBufferState, 1);
    namedGetter(realm, prototype, "detached", arrayBufferState, 2);
    namedGetter(realm, prototype, "immutable", arrayBufferState, 3);
    method(realm, prototype, "resize", 1, arrayBufferResize);
    method(realm, prototype, "slice", 2, arrayBufferSlice);
    method(realm, prototype, "sliceToImmutable", 2, arrayBufferSliceToImmutable);
    method(realm, prototype, "transfer", 0, arrayBufferTransfer, Transfer_PreserveResizability);
    method(realm, prototype, "transferToFixedLength", 0, arrayBufferTransfer, Transfer_FixedLength);
    method(realm, prototype, "transferToImmutable", 0, arrayBufferTransfer, Transfer_Immutable);
    defineTag(heap, prototype, "ArrayBuffer");
}

void defineSharedArrayBuffer(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    JsNativeObject* constructor = defineConstructor(realm, "SharedArrayBuffer", 1, arrayBufferConstruct, 1, nullptr,
        realm->objectPrototype);
    JsObject* prototype = prototypeOf(heap, constructor);
    realm->sharedArrayBufferConstructor = constructor;
    realm->sharedArrayBufferPrototype = prototype;
    getter(realm, constructor, jsWellKnownKey(heap, JsWellKnown_Species), "get [Symbol.species]", speciesGetter);
    namedGetter(realm, prototype, "byteLength", sharedBufferState, 0);
    namedGetter(realm, prototype, "maxByteLength", sharedBufferState, 1);
    namedGetter(realm, prototype, "growable", sharedBufferState, 2);
    method(realm, prototype, "grow", 1, sharedBufferGrow);
    method(realm, prototype, "slice", 2, sharedBufferSlice);
    defineTag(heap, prototype, "SharedArrayBuffer");
}

void defineTypedArrays(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    JsNativeObject* abstract = defineConstructor(realm, "TypedArray", 0, abstractConstruct, 0, nullptr,
        realm->objectPrototype);
    // %TypedArray% is no global.
    jsDeleteOwn(heap, realm->global, jsKeyName(jsNameFromText(heap, "TypedArray")));
    JsObject* prototype = prototypeOf(heap, abstract);
    realm->typedArrayPrototype = prototype;
    method(realm, abstract, "from", 1, typedArrayFrom);
    method(realm, abstract, "of", 0, typedArrayOf);
    getter(realm, abstract, jsWellKnownKey(heap, JsWellKnown_Species), "get [Symbol.species]", speciesGetter);

    namedGetter(realm, prototype, "buffer", typedArrayBuffer);
    namedGetter(realm, prototype, "byteLength", typedArraySize, 0);
    namedGetter(realm, prototype, "byteOffset", typedArraySize, 1);
    namedGetter(realm, prototype, "length", typedArraySize, 2);
    getter(realm, prototype, jsWellKnownKey(heap, JsWellKnown_ToStringTag), "get [Symbol.toStringTag]",
        typedArrayToStringTag);
    method(realm, prototype, "at", 1, typedArrayAt);
    method(realm, prototype, "copyWithin", 2, typedArrayCopyWithin);
    method(realm, prototype, "every", 1, typedArrayIterate, 0);
    method(realm, prototype, "some", 1, typedArrayIterate, 1);
    method(realm, prototype, "find", 1, typedArrayIterate, 2);
    method(realm, prototype, "findIndex", 1, typedArrayIterate, 3);
    method(realm, prototype, "findLast", 1, typedArrayIterate, 4);
    method(realm, prototype, "findLastIndex", 1, typedArrayIterate, 5);
    method(realm, prototype, "forEach", 1, typedArrayIterate, 6);
    method(realm, prototype, "fill", 1, typedArrayFill);
    method(realm, prototype, "filter", 1, typedArrayFilter);
    method(realm, prototype, "includes", 1, typedArraySearch, 0);
    method(realm, prototype, "indexOf", 1, typedArraySearch, 1);
    method(realm, prototype, "lastIndexOf", 1, typedArraySearch, 2);
    method(realm, prototype, "join", 1, typedArrayJoin, 0);
    method(realm, prototype, "toLocaleString", 0, typedArrayJoin, 1);
    method(realm, prototype, "map", 1, typedArrayMap);
    method(realm, prototype, "reduce", 1, typedArrayReduce, 0);
    method(realm, prototype, "reduceRight", 1, typedArrayReduce, 1);
    method(realm, prototype, "reverse", 0, typedArrayReverse);
    method(realm, prototype, "set", 1, typedArraySetMethod);
    method(realm, prototype, "slice", 2, typedArraySlice);
    method(realm, prototype, "sort", 1, typedArraySort, 0);
    method(realm, prototype, "toSorted", 1, typedArraySort, 1);
    method(realm, prototype, "subarray", 2, typedArraySubarray);
    method(realm, prototype, "toReversed", 0, typedArrayToReversed);
    method(realm, prototype, "with", 2, typedArrayWith);
    method(realm, prototype, "entries", 0, typedArrayIterator, PrJsIterationKind_Entries);
    method(realm, prototype, "keys", 0, typedArrayIterator, PrJsIterationKind_Keys);
    JsNativeObject* values = method(realm, prototype, "values", 0, typedArrayIterator, PrJsIterationKind_Values);
    jsDefineOwn(heap, prototype, jsWellKnownKey(heap, JsWellKnown_Iterator), jsCellValue(values),
        JsPropertyFlag_Hidden);
    // toString is Array.prototype's (ecma262/#sec-array.prototype) own.
    JsKey toString = jsKeyName(jsNameFromText(heap, "toString"));
    jsDefineOwn(heap, prototype, toString, *jsFindOwn(heap, realm->arrayPrototype, toString).value,
        JsPropertyFlag_Hidden);

    JsKey bytesPerElement = jsKeyName(jsNameFromText(heap, "BYTES_PER_ELEMENT"));
    for (uint32_t type = 0; type < JsElementType_Count; ++type) {
        JsNativeObject* constructor = defineConstructor(realm, kTypeNames[type], 3, typedArrayConstruct, type, abstract,
            prototype);
        JsObject* typePrototype = prototypeOf(heap, constructor);
        realm->typedArrayConstructors[type] = constructor;
        realm->typedArrayPrototypes[type] = typePrototype;
        jsDefineOwn(heap, constructor, bytesPerElement, jsNumber(kTypeSizes[type]), 0);
        jsDefineOwn(heap, typePrototype, bytesPerElement, jsNumber(kTypeSizes[type]), 0);
    }
}

void defineDataView(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    JsNativeObject* constructor = defineConstructor(realm, "DataView", 1, dataViewConstruct, 0, nullptr,
        realm->objectPrototype);
    JsObject* prototype = prototypeOf(heap, constructor);
    realm->dataViewPrototype = prototype;
    namedGetter(realm, prototype, "buffer", dataViewBuffer);
    namedGetter(realm, prototype, "byteLength", dataViewSize, 0);
    namedGetter(realm, prototype, "byteOffset", dataViewSize, 1);
    for (uint32_t i = 0; i < countOf(kViewTypes); ++i) {
        for (uint32_t set = 0; set < 2; ++set) {
            PrRawString name = prRawStringCopy(set != 0 ? "set" : "get");
            prRawStringAppend(&name, kViewTypeNames[i]);
            method(realm, prototype, prRawStringView(&name), set != 0 ? 2 : 1, dataViewAccess,
                i + set * uint32_t(countOf(kViewTypes)));
            prRawStringReset(&name);
        }
    }
    defineTag(heap, prototype, "DataView");
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// The exotic object's steps

bool jsTypedArrayKey(const JsHeap* heap, JsKey key, double* out) {
    if (key.isIndex) {
        *out = double(key.value);
        return true;
    }
    if (jsNameIsSymbol(key.value))
        return false;
    // CanonicalNumericIndexString (ecma262/#sec-canonicalnumericindexstring): "-0", or a string that is the text of the
    // number that it converts to.
    const JsString* name = jsNameString(heap, key.value);
    PrStringView text = jsStringView(name);
    if (text.size == 0)
        return false;
    char first = text.data[0];
    if (!(first == '-' || first == 'I' || first == 'N' || (first >= '0' && first <= '9')))
        return false;
    if (text == "-0") {
        *out = -0.0;
        return true;
    }
    double number = jsStringToNumber(name);
    char digits[kPrF64TextMaxBytes];
    PrStringView canonical = {digits, prF64Format(number, digits)};
    if (canonical != text)
        return false;
    *out = number;
    return true;
}

uint32_t jsTypedArrayElementSize(const JsInternalObject* array) {
    return elementSize(array);
}

bool jsViewOutOfBounds(const JsInternalObject* view) {
    const JsArrayBuffer* buffer = bufferOf(view);
    size_t start = view->view->byteOffset;
    if (buffer->detached || start > buffer->byteLength)
        return true;
    if (view->view->lengthTracking)
        return false;
    // Compared by division, so that no length, as one that a deserialized view gives, overflows the product.
    size_t size = view->objectClass == JsObjectClass_TypedArray ? elementSize(view) : 1;
    return view->view->length > (buffer->byteLength - start) / size;
}

bool jsViewImmutable(const JsInternalObject* view) {
    return bufferOf(view)->immutable;
}

bool jsTypedArrayFixedLength(const JsInternalObject* array) {
    return !array->view->lengthTracking && !bufferOf(array)->resizable;
}

size_t jsTypedArrayLength(const JsInternalObject* array) {
    if (jsViewOutOfBounds(array))
        return 0;
    if (!array->view->lengthTracking)
        return array->view->length;
    return (bufferOf(array)->byteLength - array->view->byteOffset) / elementSize(array);
}

bool jsTypedArrayHasIndex(const JsInternalObject* array, double index) {
    if (index != prF64Trunc(index) || (index == 0 && prF64SignBit(index)))
        return false;
    return index >= 0 && index < double(jsTypedArrayLength(array));
}

size_t jsViewByteLength(const JsInternalObject* view) {
    if (jsViewOutOfBounds(view))
        return 0;
    if (view->objectClass == JsObjectClass_TypedArray)
        return jsTypedArrayLength(view) * elementSize(view);
    return view->view->lengthTracking ? bufferOf(view)->byteLength - view->view->byteOffset : view->view->length;
}

uint8_t* jsTypedArrayElement(const JsInternalObject* array, size_t index) {
    return elementAt(array, index);
}

PrJsValue jsTypedArrayGet(JsHeap* heap, const JsInternalObject* array, double index) {
    if (!jsTypedArrayHasIndex(array, index))
        return kJsUndefined;
    return loadElement(heap, elementAt(array, size_t(index)), array->view->type);
}

bool jsTypedArraySet(JsRealm* realm, JsInternalObject* array, double index, PrJsValue value) {
    PrJsValue content = kJsUndefined;
    if (!toContent(realm, array->view->type, value, &content))
        return false;
    if (jsTypedArrayHasIndex(array, index))
        storeElement(elementAt(array, size_t(index)), array->view->type, content);
    return true;
}

JsInternalObject* jsArrayBufferCreate(JsHeap* heap, JsObject* proto, size_t byteLength) {
    JsInternalObject* buffer = jsObjectCreateAs<JsInternalObject>(heap, proto, JsObjectClass_ArrayBuffer);
    buffer->arrayBuffer = static_cast<JsArrayBuffer*>(prMemoryAllocZeroed(sizeof(JsArrayBuffer)));
    buffer->arrayBuffer->data = static_cast<uint8_t*>(prMemoryAllocZeroed(byteLength != 0 ? byteLength : 1));
    buffer->arrayBuffer->byteLength = byteLength;
    jsArrayBufferAccount(heap, buffer->arrayBuffer);
    return buffer;
}

JsInternalObject* jsArrayBufferCreateResizable(JsHeap* heap, JsObject* proto, size_t byteLength, size_t maxByteLength) {
    JsInternalObject* buffer = jsArrayBufferCreate(heap, proto, byteLength);
    buffer->arrayBuffer->resizable = true;
    buffer->arrayBuffer->maxByteLength = maxByteLength;
    return buffer;
}

void jsArrayBufferDetach(JsInternalObject* buffer) {
    JsArrayBuffer* bytes = buffer->arrayBuffer;
    if (bytes->detachKey == nullptr)
        prMemoryFree(bytes->data);
    bytes->data = nullptr;
    bytes->byteLength = 0;
    bytes->detached = true;
    jsArrayBufferAccount(jsCellHeap(buffer), bytes);
}

void jsArrayBufferAccount(JsHeap* heap, JsArrayBuffer* bytes) {
    size_t owned = bytes->data != nullptr && bytes->detachKey == nullptr ? bytes->byteLength : 0;
    jsHeapAdjustExternal(heap, int64_t(owned) - int64_t(bytes->accounted));
    bytes->accounted = owned;
}

JsInternalObject* jsArrayBufferCreateOver(JsHeap* heap, JsObject* proto, uint8_t* PR_NULLABLE data, size_t byteLength,
        const void* detachKey) {
    JsInternalObject* buffer = jsObjectCreateAs<JsInternalObject>(heap, proto, JsObjectClass_ArrayBuffer);
    buffer->arrayBuffer = static_cast<JsArrayBuffer*>(prMemoryAllocZeroed(sizeof(JsArrayBuffer)));
    buffer->arrayBuffer->data = data;
    buffer->arrayBuffer->byteLength = byteLength;
    buffer->arrayBuffer->detachKey = detachKey;
    return buffer;
}

JsInternalObject* jsViewCreate(JsHeap* heap, JsObject* proto, JsObjectClass objectClass,
        JsInternalObject* PR_NULLABLE buffer, JsBufferView view) {
    JsInternalObject* object = jsObjectCreateAs<JsInternalObject>(heap, proto, objectClass);
    object->target = buffer;
    object->view = static_cast<JsBufferView*>(prMemoryAlloc(sizeof(JsBufferView)));
    *object->view = view;
    return object;
}

JsInternalObject* jsTypedArrayCreate(JsRealm* realm, JsElementType type, const uint8_t* PR_NULLABLE bytes, size_t size) {
    JsHeap* heap = realm->heap;
    JsInternalObject* buffer = jsArrayBufferCreate(heap, realm->arrayBufferPrototype, size);
    if (size != 0)
        prMemCopy(buffer->arrayBuffer->data, bytes, size);
    JsBufferView view = {.byteOffset = 0, .length = size / kTypeSizes[type], .type = type};
    return jsViewCreate(heap, realm->typedArrayPrototypes[type], JsObjectClass_TypedArray, buffer, view);
}

void jsTypedArrayInit(JsRealm* realm) {
    defineArrayBuffer(realm);
    defineSharedArrayBuffer(realm);
    defineTypedArrays(realm);
    defineDataView(realm);
}

} // namespace pr_impl
