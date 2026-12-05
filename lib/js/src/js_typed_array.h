// ArrayBuffer, the typed arrays and DataView. A buffer owns its bytes. A typed array or a DataView is a view of a
// buffer: the buffer in `target`, and where the view lies in it in `view`. A typed array is an exotic object whose
// numeric keys are its elements, which the property operations ask this module about.
//
// ecma262 - https://tc39.es/ecma262/#sec-arraybuffer-objects

#pragma once

#include "js/src/js_heap.h"
#include "js/src/js_object.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The type of a typed array's elements, in the order of the table of the TypedArray (ecma262/#sec-typedarray)
// constructors.
enum {
    JsElementType_Int8,
    JsElementType_Uint8,
    JsElementType_Uint8Clamped,
    JsElementType_Int16,
    JsElementType_Uint16,
    JsElementType_Int32,
    JsElementType_Uint32,
    JsElementType_BigInt64,
    JsElementType_BigUint64,
    JsElementType_Float16,
    JsElementType_Float32,
    JsElementType_Float64,
    JsElementType_Count,
};
typedef uint8_t JsElementType;
static_assert(JsElementType_Count == kJsElementTypeCount);

// Returns true if a type's elements are BigInts, whose content type (ecma262/#sec-typedarray-objects) is BigInt rather
// than Number.
inline bool jsElementTypeIsBigInt(JsElementType type) {
    return type == JsElementType_BigInt64 || type == JsElementType_BigUint64;
}

// The bytes of an ArrayBuffer or a SharedArrayBuffer. A detached buffer has none. A resizable buffer's length changes
// up to its maximum, and its bytes are reallocated as it does, so a view finds them through its buffer at each access.
// A SharedArrayBuffer never detaches, and its resizable kind, a growable one, only grows.
struct JsArrayBuffer {
    uint8_t* PR_NULLABLE data;
    size_t byteLength;
    size_t maxByteLength;                   // [[ArrayBufferMaxByteLength]] of a resizable buffer
    const void* PR_NULLABLE detachKey;      // [[ArrayBufferDetachKey]], of a buffer whose bytes the host owns
    bool detached;
    bool resizable;
    bool immutable;                         // [[ArrayBufferIsImmutable]]: its bytes never change, and it never detaches
    bool shared;                            // whether the bytes are a SharedArrayBuffer's Shared Data Block
    size_t accounted;                       // the bytes that the heap counts of it (jsArrayBufferAccount)
};

// Where a view lies in its buffer: its first byte, and its length, in elements for a typed array and in bytes for a
// DataView. A view that tracks its resizable buffer's length ([[ArrayLength]] or [[ByteLength]] auto) has no length of
// its own, and holds the bytes from its offset to the buffer's end. A view whose buffer is detached, or now too short
// for it, is out of bounds, and has no elements.
struct JsBufferView {
    size_t byteOffset;
    size_t length;
    JsElementType type;         // the type of a typed array's elements
    bool lengthTracking;
};

// The most bytes that a buffer holds.
constexpr size_t kJsMaxByteLength = size_t(1) << 31;

// Returns true if the key is a CanonicalNumericIndexString's (ecma262/#sec-canonicalnumericindexstring), a key that a
// typed array reads as a number, and writes the number.
bool jsTypedArrayKey(const JsHeap* heap, JsKey key, double* out);

// TypedArrayElementSize (ecma262/#sec-typedarrayelementsize). The size in bytes of the typed array's elements.
uint32_t jsTypedArrayElementSize(const JsInternalObject* array);

// IsTypedArrayOutOfBounds (ecma262/#sec-istypedarrayoutofbounds) and IsViewOutOfBounds
// (ecma262/#sec-isviewoutofbounds): whether a typed array's or a DataView's buffer is detached, or too short for it.
bool jsViewOutOfBounds(const JsInternalObject* view);

// IsImmutableBuffer (tc39/proposal-immutable-arraybuffer) of a typed array's or a DataView's buffer.
bool jsViewImmutable(const JsInternalObject* view);

// IsTypedArrayFixedLength (ecma262/#sec-istypedarrayfixedlength): whether a typed array's length can never change,
// which it can if it tracks its buffer's length or its buffer is resizable.
bool jsTypedArrayFixedLength(const JsInternalObject* array);

// TypedArrayLength (ecma262/#sec-typedarraylength). The typed array's length, which is 0 while it is out of bounds, and
// IsValidIntegerIndex (ecma262/#sec-isvalidintegerindex).
size_t jsTypedArrayLength(const JsInternalObject* array);
bool jsTypedArrayHasIndex(const JsInternalObject* array, double index);

// TypedArrayByteLength (ecma262/#sec-typedarraybytelength) and GetViewByteLength (ecma262/#sec-getviewbytelength): the
// bytes that a typed array or a DataView spans, which are none while it is out of bounds.
size_t jsViewByteLength(const JsInternalObject* view);

// The address of the typed array's element `index`, which it must have.
uint8_t* jsTypedArrayElement(const JsInternalObject* array, size_t index);

// TypedArrayGetElement (ecma262/#sec-typedarraygetelement): the element at `index`, or undefined if it has none there.
// A BigInt element too wide to hold inline is allocated in `heap`.
PrJsValue jsTypedArrayGet(JsHeap* heap, const JsInternalObject* array, double index);

// TypedArraySetElement (ecma262/#sec-typedarraysetelement): converts the value to the array's content type, a BigInt or
// a number, and writes it at `index` if the array has an element there.
bool jsTypedArraySet(JsRealm* realm, JsInternalObject* array, double index, PrJsValue value);

// AllocateArrayBuffer (ecma262/#sec-allocatearraybuffer): creates a buffer of `byteLength` zeroed bytes, whose
// prototype is `proto`.
JsInternalObject* jsArrayBufferCreate(JsHeap* heap, JsObject* proto, size_t byteLength);

// AllocateArrayBuffer with a maximum: creates a resizable buffer of `byteLength` zeroed bytes, which may grow to
// `maxByteLength`.
JsInternalObject* jsArrayBufferCreateResizable(JsHeap* heap, JsObject* proto, size_t byteLength, size_t maxByteLength);

// DetachArrayBuffer (ecma262/#sec-detacharraybuffer): the buffer gives up its bytes, which it frees unless the host
// owns them, and every view of it then has none.
void jsArrayBufferDetach(JsInternalObject* buffer);

// Counts a buffer's own bytes, those that it allocated and frees, as the heap's external memory, after they change: the
// heap counts what the buffer last told it of, which this updates.
void jsArrayBufferAccount(JsHeap* heap, JsArrayBuffer* bytes);

// Creates an ArrayBuffer over bytes that the host owns, which only a detach with `detachKey` detaches.
JsInternalObject* jsArrayBufferCreateOver(JsHeap* heap, JsObject* proto, uint8_t* PR_NULLABLE data, size_t byteLength,
    const void* detachKey);

// A typed array or a DataView, by `objectClass`, whose prototype is `proto`, where `view` places it in `buffer`. A
// typed array that allocates its own buffer once it has its length has a null buffer until then.
JsInternalObject* jsViewCreate(JsHeap* heap, JsObject* proto, JsObjectClass objectClass,
    JsInternalObject* PR_NULLABLE buffer, JsBufferView view);

// TypedArrayCreate (ecma262/#sec-typedarraycreate). Creates a typed array of `type` of a copy of `bytes`, a whole
// number of elements, with a buffer of its own.
JsInternalObject* jsTypedArrayCreate(JsRealm* realm, JsElementType type, const uint8_t* PR_NULLABLE bytes, size_t size);

// Defines ArrayBuffer, SharedArrayBuffer, %TypedArray% and its constructors, and DataView.
void jsTypedArrayInit(JsRealm* realm);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
