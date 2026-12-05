// Structured serialization of values (pr/js.h's prJsSerialize and prJsDeserialize), as
// html/#structuredserializeinternal and html/#structureddeserialize describe it. The bytes are the count of the
// platform objects that the serialization transfers, the count of the ArrayBuffers that it transfers and each one's
// contents as the transfer found them, then a tag for each value, then its parts. The transferred objects are the first
// numbers, the platform objects and then the buffers, and any other object is numbered in the order in which the
// serialization meets it, before its parts, so that a reference to it, as a cycle makes, writes its number. A
// deserialization numbers the transferred platform objects that it is given, the buffers that it makes, and the objects
// that it makes in the same order.
//
// html - https://html.spec.whatwg.org/multipage/structured-data.html

#include "pr/js_serialize.h"
#include "js/src/js_serialize.h"

#include "pr/count_of.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"

#include "js/src/js_api.h"
#include "js/src/js_bigint.h"
#include "js/src/js_collection.h"
#include "js/src/js_interp.h"
#include "js/src/js_object.h"
#include "js/src/js_regexp.h"
#include "js/src/js_typed_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

namespace {

enum {
    SerialTag_Undefined,
    SerialTag_Null,
    SerialTag_True,
    SerialTag_False,
    SerialTag_Number,
    SerialTag_String,
    SerialTag_Reference,        // an object that the bytes already hold, by its number
    SerialTag_Boolean,          // a Boolean object, then its value
    SerialTag_NumberObject,
    SerialTag_StringObject,
    SerialTag_Date,
    SerialTag_RegExp,           // its source, then its JsRegExpFlags
    SerialTag_ArrayBuffer,      // its bytes, then whether it is resizable, and its maximum length
    SerialTag_TypedArray,       // its JsElementType, its offset and length, or kTrackingLength, then its buffer
    SerialTag_DataView,         // its offset and length, or kTrackingLength, then its buffer
    SerialTag_Map,              // its count of entries, then each key and value
    SerialTag_Set,              // its count of values, then each
    SerialTag_Error,            // its kind, then its message, its stack and its cause, each after whether it has one
    SerialTag_Array,            // its length, its count of properties, then each name and value
    SerialTag_Object,           // its count of properties, then each name and value
    SerialTag_Platform,         // its class, then what the class writes
    SerialTag_BigInt,           // whether it is negative, then its magnitude's hexadecimal digits
    SerialTag_BigIntObject,     // a BigInt object, then its BigInt as SerialTag_BigInt writes it
};
typedef uint8_t SerialTag;

// The length of a view that tracks its buffer's length.
constexpr uint64_t kTrackingLength = UINT64_MAX;

// The deepest value that a serialization follows, past which it is not serializable, as a stack limit is.
constexpr uint32_t kMaxDepth = 1000;

// The kinds of error that a serialization keeps (html/#structuredserializeinternal), by PrJsErrorKind. Any other name
// is Error's.
constexpr PrJsErrorKind kErrorKinds[] = {
    PrJsErrorKind_Error, PrJsErrorKind_EvalError, PrJsErrorKind_RangeError, PrJsErrorKind_ReferenceError,
    PrJsErrorKind_SyntaxError, PrJsErrorKind_TypeError, PrJsErrorKind_URIError,
};
constexpr PrStringView kErrorNames[] = {
    "Error", "EvalError", "RangeError", "ReferenceError", "SyntaxError", "TypeError", "URIError",
};
static_assert(countOf(kErrorKinds) == countOf(kErrorNames));

// Throws a RangeError for bytes that would grow past what a buffer holds, which ends the serialization.
bool tooLarge(JsSerialWriter* w) {
    jsThrow(w->realm, PrJsErrorKind_RangeError, "the serialization is too large");
    if (w->status == PrJsSerializeStatus_Ok)
        w->status = PrJsSerializeStatus_Threw;
    return false;
}

// Appends bytes, which a serialization that has ended, as a host's writes may follow it, drops.
void putBytes(JsSerialWriter* w, const void* data, size_t size) {
    if (w->status != PrJsSerializeStatus_Ok)
        return;
    if (size > UINT32_MAX - w->out.size) {
        tooLarge(w);
        return;
    }
    prTextBufferAppend(&w->out, {static_cast<const char*>(data), size});
}

void putTag(JsSerialWriter* w, SerialTag tag) {
    putBytes(w, &tag, 1);
}

void putU32(JsSerialWriter* w, uint32_t value) {
    putBytes(w, &value, sizeof(value));
}

void putU64(JsSerialWriter* w, uint64_t value) {
    putBytes(w, &value, sizeof(value));
}

void putF64(JsSerialWriter* w, double value) {
    putBytes(w, &value, sizeof(value));
}

void putText(JsSerialWriter* w, PrStringView text) {
    putU64(w, text.size);
    putBytes(w, text.data, text.size);
}

void putString(JsSerialWriter* w, const JsString* string) {
    putText(w, jsStringView(string));
}

// Records a value that is not serializable, which ends the serialization.
bool notSerializable(JsSerialWriter* w) {
    if (w->status == PrJsSerializeStatus_Ok)
        w->status = PrJsSerializeStatus_NotSerializable;
    return false;
}

bool threw(JsSerialWriter* w) {
    if (w->status == PrJsSerializeStatus_Ok)
        w->status = PrJsSerializeStatus_Threw;
    return false;
}

bool writeValue(JsSerialWriter* w, PrJsValue value);

// The properties of an ordinary object or an array: its own enumerable string keys that it still has once each is
// reached, each with the value that Get reads.
bool writeProperties(JsSerialWriter* w, JsObject* object) {
    JsRealm* realm = w->realm;
    RawArray<JsKey> keys = {};
    if (!jsOwnKeysFiltered(realm, object, JsKeyFilter(JsKeyFilter_Strings | JsKeyFilter_Enumerable), &keys)) {
        keys.reset();
        return threw(w);
    }
    // The count, which a property that goes before it is reached leaves too high, is patched once all are written.
    size_t countAt = w->out.size;
    putU32(w, 0);
    uint32_t written = 0;
    bool ok = true;
    for (uint32_t i = 0; i < keys.count && ok && w->status == PrJsSerializeStatus_Ok; ++i) {
        JsDescriptor descriptor = {};
        ok = jsGetOwnProperty(realm, object, keys.data[i], &descriptor) || threw(w);
        if (!ok || descriptor.fields == 0)
            continue;
        PrJsValue value = kJsUndefined;
        JsString* name = jsStringOf(jsKeyValue(realm->heap, keys.data[i]));
        ok = (name != nullptr || jsToString(realm, jsKeyValue(realm->heap, keys.data[i]), &name) || threw(w)) &&
            (jsGet(realm, jsCellValue(object), keys.data[i], &value) || threw(w));
        if (!ok)
            break;
        putString(w, name);
        ok = writeValue(w, value);
        ++written;
    }
    keys.reset();
    if (w->status != PrJsSerializeStatus_Ok)
        return false;
    prMemCopy(w->out.data + countAt, &written, sizeof(written));
    return ok;
}

// An error's kind, by its name, its message if it has its own as a data property, its stack, and its cause, if it has
// its own as a data property (html/#structuredserializeinternal).
bool writeError(JsSerialWriter* w, JsObject* error) {
    JsRealm* realm = w->realm;
    JsHeap* heap = realm->heap;
    PrJsValue nameValue = kJsUndefined;
    JsString* name = nullptr;
    if (!jsGet(realm, jsCellValue(error), jsKeyName(heap->nameName), &nameValue) || !jsToString(realm, nameValue, &name))
        return threw(w);
    uint32_t kind = 0;
    for (uint32_t i = 0; i < countOf(kErrorNames); ++i) {
        if (jsStringView(name) == kErrorNames[i])
            kind = i;
    }
    JsDescriptor message = {};
    JsString* text = nullptr;
    if (!jsGetOwnProperty(realm, error, jsKeyName(heap->nameMessage), &message))
        return threw(w);
    bool hasMessage = message.has(JsDescriptorField_Value);
    if (hasMessage && !jsToString(realm, message.value, &text))
        return threw(w);
    // html/#structuredserializeinternal: the stack goes with the error.
    const JsString* stackText = jsObjectStack(heap, error);
    putTag(w, SerialTag_Error);
    putU32(w, kind);
    putU32(w, hasMessage ? 1 : 0);
    if (hasMessage)
        putString(w, text);
    putU32(w, stackText != nullptr ? 1 : 0);
    if (stackText != nullptr)
        putString(w, stackText);
    JsDescriptor cause = {};
    if (!jsGetOwnProperty(realm, error, jsKeyName(jsNameFromText(heap, "cause")), &cause))
        return threw(w);
    bool hasCause = cause.has(JsDescriptorField_Value);
    putU32(w, hasCause ? 1 : 0);
    return !hasCause || writeValue(w, cause.value);
}

// A Map's entries or a Set's values, which the serialization copies before it writes any, since writing one may run
// script that changes the collection.
bool writeCollection(JsSerialWriter* w, const JsInternalObject* collection, bool map) {
    RawArray<PrJsValue> entries = {};
    for (const JsEntry* entry = jsCollectionFirst(collection); entry != nullptr; entry = jsEntryLive(entry->next)) {
        entries.push(entry->key);
        if (map)
            entries.push(entry->value);
    }
    // The copy keeps the values on the heap's stack, where a collection that script starts sees them.
    JsHeap* heap = w->realm->heap;
    uint32_t base = heap->stack.count;
    if (!heap->stack.room(entries.count)) {
        entries.reset();
        return notSerializable(w);
    }
    for (uint32_t i = 0; i < entries.count; ++i)
        heap->stack.push(entries.data[i]);
    putTag(w, map ? SerialTag_Map : SerialTag_Set);
    putU32(w, map ? entries.count / 2 : entries.count);
    bool ok = true;
    for (uint32_t i = 0; i < entries.count && ok; ++i)
        ok = writeValue(w, heap->stack.data[base + i]);
    heap->stack.count = base;
    entries.reset();
    return ok;
}

bool writePlatform(JsSerialWriter* w, const JsWrapperObject* wrapper) {
    const PrJsHostClass* hostClass = wrapper->hostClass;
    if (hostClass->serializeFn == nullptr || hostClass->deserializeFn == nullptr)
        return notSerializable(w);
    putTag(w, SerialTag_Platform);
    putU64(w, uint64_t(uintptr_t(hostClass)));
    return hostClass->serializeFn(static_cast<PrJsRealm*>(w->realm), wrapper->handle,
        static_cast<PrJsSerialWriter*>(w)) || threw(w);
}

// A BigInt's sign and the hexadecimal digits of its magnitude.
void putBigInt(JsSerialWriter* w, PrJsValue bigint) {
    JsHeap* heap = w->realm->heap;
    // A radix that is a power of two writes the digits in one pass, which nothing stops.
    const JsString* hex = jsBigIntToString(w->realm, bigint, 16);
    PR_ASSERT(hex != nullptr);
    PrStringView text = jsStringView(hex);
    bool negative = text.size != 0 && text.data[0] == '-';
    putU32(w, negative ? 1 : 0);
    putString(w, jsStringFromText(heap, negative ? PrStringView{text.data + 1, text.size - 1} : text));
}

bool writeObject(JsSerialWriter* w, JsObject* object) {
    const JsInternalObject* internal = JsInternalObject::holds(object->objectClass) ? jsAs<JsInternalObject>(object) : nullptr;
    switch (object->objectClass) {
        case JsObjectClass_Boolean:
            putTag(w, SerialTag_Boolean);
            putU32(w, jsToBoolean(internal->primitive) ? 1 : 0);
            return true;
        case JsObjectClass_Number:
            putTag(w, SerialTag_NumberObject);
            putF64(w, jsNumberOf(internal->primitive));
            return true;
        case JsObjectClass_String:
            putTag(w, SerialTag_StringObject);
            putString(w, jsStringOf(internal->primitive));
            return true;
        case JsObjectClass_BigInt:
            putTag(w, SerialTag_BigIntObject);
            putBigInt(w, internal->primitive);
            return true;
        case JsObjectClass_Date:
            putTag(w, SerialTag_Date);
            putF64(w, jsNumberOf(internal->primitive));
            return true;
        case JsObjectClass_RegExp:
            putTag(w, SerialTag_RegExp);
            putString(w, jsStringOf(internal->primitive));
            putU32(w, JsRegExpFlags(internal->magic));
            return true;
        case JsObjectClass_ArrayBuffer:
            // A SharedArrayBuffer's data block is shared only within an agent cluster that is cross-origin isolated
            // (html/#structuredserializeinternal), which no realm here is.
            if (internal->arrayBuffer->detached || internal->arrayBuffer->shared)
                return notSerializable(w);
            putTag(w, SerialTag_ArrayBuffer);
            putText(w, {reinterpret_cast<const char*>(internal->arrayBuffer->data), internal->arrayBuffer->byteLength});
            putU32(w, internal->arrayBuffer->resizable ? 1 : 0);
            putU64(w, internal->arrayBuffer->maxByteLength);
            return true;
        case JsObjectClass_TypedArray:
        case JsObjectClass_DataView:
            // html/#structuredserializeinternal: a view out of its buffer's bounds is not serializable.
            if (jsViewOutOfBounds(internal))
                return notSerializable(w);
            // A DataView's view has no type of element.
            putTag(w, object->objectClass == JsObjectClass_TypedArray ? SerialTag_TypedArray : SerialTag_DataView);
            putU32(w, object->objectClass == JsObjectClass_TypedArray ? internal->view->type : 0);
            putU64(w, internal->view->byteOffset);
            putU64(w, internal->view->lengthTracking ? kTrackingLength : internal->view->length);
            return writeValue(w, jsCellValue(internal->target));
        case JsObjectClass_Map:
            return writeCollection(w, internal, true);
        case JsObjectClass_Set:
            return writeCollection(w, internal, false);
        case JsObjectClass_Error:
            return writeError(w, object);
        case JsObjectClass_Array:
            putTag(w, SerialTag_Array);
            putU32(w, jsAs<JsArrayObject>(object)->length);
            return writeProperties(w, object);
        case JsObjectClass_Plain:
            putTag(w, SerialTag_Object);
            return writeProperties(w, object);
        case JsObjectClass_Wrapper:
            return writePlatform(w, jsAs<JsWrapperObject>(object));
        default:
            // A function, a proxy, and any other object with internal slots of its own.
            return notSerializable(w);
    }
}

bool writeValue(JsSerialWriter* w, PrJsValue value) {
    // A serialization that has ended, as one that grew too large does, writes nothing more and runs no more script.
    if (w->status != PrJsSerializeStatus_Ok)
        return false;
    if (jsIsUndefined(value)) {
        putTag(w, SerialTag_Undefined);
        return true;
    }
    if (jsIsNull(value)) {
        putTag(w, SerialTag_Null);
        return true;
    }
    if (jsIsBool(value)) {
        putTag(w, jsToBoolean(value) ? SerialTag_True : SerialTag_False);
        return true;
    }
    if (jsIsNumber(value)) {
        putTag(w, SerialTag_Number);
        putF64(w, jsNumberOf(value));
        return true;
    }
    if (JsString* string = jsStringOf(value)) {
        putTag(w, SerialTag_String);
        putString(w, string);
        return true;
    }
    if (jsIsBigInt(value)) {
        putTag(w, SerialTag_BigInt);
        putBigInt(w, value);
        return true;
    }
    JsObject* object = jsObjectOf(value);
    if (object == nullptr)
        return notSerializable(w);
    uint32_t slot = w->memory.find(uintptr_t(object));
    if (slot != kArrayMissing) {
        putTag(w, SerialTag_Reference);
        putU32(w, w->memory.values.data[slot]);
        return true;
    }
    if (w->depth >= kMaxDepth || !jsCheckInterrupt(w->realm))
        return w->depth >= kMaxDepth ? notSerializable(w) : threw(w);
    // The memory knows the object by its address, so the object lives as long as the serialization does: a getter may
    // drop it, and a new object at its address would otherwise be written as a reference to it.
    jsScopeKeep(w->realm->heap, value);
    *w->memory.findOrInsert(uintptr_t(object), w->count) = w->count;
    ++w->count;
    ++w->depth;
    bool ok = writeObject(w, object);
    --w->depth;
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Reading

bool getBytes(JsSerialReader* r, void* out, size_t size) {
    if (r->bytes.size - r->at < size)
        return false;
    prMemCopy(out, r->bytes.data + r->at, size);
    r->at += size;
    return true;
}

bool getTag(JsSerialReader* r, SerialTag* out) {
    return getBytes(r, out, 1);
}

bool getU32(JsSerialReader* r, uint32_t* out) {
    return getBytes(r, out, sizeof(*out));
}

bool getU64(JsSerialReader* r, uint64_t* out) {
    return getBytes(r, out, sizeof(*out));
}

bool getF64(JsSerialReader* r, double* out) {
    return getBytes(r, out, sizeof(*out));
}

bool getText(JsSerialReader* r, PrStringView* out) {
    uint64_t size = 0;
    if (!getU64(r, &size) || r->bytes.size - r->at < size)
        return false;
    *out = {r->bytes.data + r->at, size_t(size)};
    r->at += size_t(size);
    return true;
}

bool getString(JsSerialReader* r, JsString** out) {
    PrStringView text = {};
    if (!getText(r, &text))
        return false;
    *out = jsStringFromText(r->realm->heap, text);
    return true;
}

// Bytes that end where a value should be, which only a host's own serialization can make.
bool malformed(JsSerialReader* r) {
    return jsThrow(r->realm, PrJsErrorKind_TypeError, "the serialized value is malformed");
}

// Numbers an object, in the order in which the serialization met it. A slot that a view reserves before its buffer is
// filled in once the view is made.
uint32_t remember(JsSerialReader* r, JsObject* PR_NULLABLE object) {
    r->objects.push(object);
    return r->objects.count - 1;
}

bool readValue(JsSerialReader* r, PrJsValue* out);

// Reads an ArrayBuffer's bytes, whether it is resizable and its maximum length, and makes and numbers the buffer, in
// the current scope. Returns null, with an exception pending, for bytes that are malformed.
JsInternalObject* PR_NULLABLE readArrayBuffer(JsSerialReader* r) {
    PrStringView bytes = {};
    uint32_t resizable = 0;
    uint64_t maxByteLength = 0;
    if (!getText(r, &bytes) || !getU32(r, &resizable) || !getU64(r, &maxByteLength) ||
            (resizable != 0 && (maxByteLength < bytes.size || maxByteLength > kJsMaxByteLength))) {
        malformed(r);
        return nullptr;
    }
    JsHeap* heap = r->realm->heap;
    JsObject* proto = r->realm->arrayBufferPrototype;
    JsInternalObject* arrayBuffer = nullptr;
    // The maximum length is at most kJsMaxByteLength, which the check above made sure of, so it fits a size_t.
    if (resizable != 0)
        arrayBuffer = jsArrayBufferCreateResizable(heap, proto, bytes.size, size_t(maxByteLength));
    else
        arrayBuffer = jsArrayBufferCreate(heap, proto, bytes.size);
    if (bytes.size != 0)
        prMemCopy(arrayBuffer->arrayBuffer->data, bytes.data, bytes.size);
    jsScopeKeep(heap, jsCellValue(arrayBuffer));
    remember(r, arrayBuffer);
    return arrayBuffer;
}

bool readProperties(JsSerialReader* r, JsObject* object) {
    uint32_t count = 0;
    if (!getU32(r, &count))
        return malformed(r);
    for (uint32_t i = 0; i < count; ++i) {
        JsString* name = nullptr;
        PrJsValue value = kJsUndefined;
        JsKey key = {};
        if (!getString(r, &name))
            return malformed(r);
        if (!readValue(r, &value) || !jsToPropertyKey(r->realm, jsCellValue(name), &key) ||
                !jsCreateDataProperty(r->realm, object, key, value))
            return false;
    }
    return true;
}

// A BigInt that putBigInt wrote.
bool getBigInt(JsSerialReader* r, PrJsValue* out) {
    uint32_t negative = 0;
    JsString* digits = nullptr;
    if (!getU32(r, &negative) || !getString(r, &digits))
        return false;
    PrStringView text = jsStringView(digits);
    for (size_t i = 0; i < text.size; ++i) {
        char c = text.data[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    }
    JsHeap* heap = r->realm->heap;
    PrJsValue magnitude = jsBigIntFromDigits(heap, text, 16);
    *out = negative != 0 ? jsBigIntNegate(heap, magnitude) : magnitude;
    return true;
}

bool readObject(JsSerialReader* r, SerialTag tag, PrJsValue* out) {
    JsRealm* realm = r->realm;
    JsHeap* heap = realm->heap;
    JsObject* object = nullptr;
    switch (tag) {
        case SerialTag_Boolean:
        case SerialTag_NumberObject:
        case SerialTag_StringObject:
        case SerialTag_BigIntObject: {
            PrJsValue primitive = kJsUndefined;
            uint32_t flag = 0;
            double number = 0;
            JsString* string = nullptr;
            if (tag == SerialTag_Boolean && getU32(r, &flag))
                primitive = jsBool(flag != 0);
            else if (tag == SerialTag_NumberObject && getF64(r, &number))
                primitive = jsNumber(number);
            else if (tag == SerialTag_StringObject && getString(r, &string))
                primitive = jsCellValue(string);
            else if (tag != SerialTag_BigIntObject || !getBigInt(r, &primitive))
                return malformed(r);
            if (!jsToObject(realm, primitive, &object))
                return false;
            remember(r, object);
            break;
        }
        case SerialTag_Date: {
            double time = 0;
            if (!getF64(r, &time))
                return malformed(r);
            JsInternalObject* date = jsObjectCreateAs<JsInternalObject>(heap, realm->datePrototype, JsObjectClass_Date);
            date->primitive = jsNumber(time);
            object = date;
            remember(r, object);
            break;
        }
        case SerialTag_RegExp: {
            JsString* source = nullptr;
            uint32_t flags = 0;
            if (!getString(r, &source) || !getU32(r, &flags))
                return malformed(r);
            JsInternalObject* regexp = nullptr;
            if (!jsRegExpCreate(realm, source, JsRegExpFlags(flags), &regexp))
                return false;
            object = regexp;
            remember(r, object);
            break;
        }
        case SerialTag_ArrayBuffer:
            object = readArrayBuffer(r);
            if (object == nullptr)
                return false;
            break;
        case SerialTag_TypedArray:
        case SerialTag_DataView: {
            uint32_t type = 0;
            uint64_t offset = 0;
            uint64_t length = 0;
            if (!getU32(r, &type) || !getU64(r, &offset) || !getU64(r, &length) ||
                    (tag == SerialTag_TypedArray && type >= JsElementType_Count))
                return malformed(r);
            uint32_t slot = remember(r, nullptr);
            PrJsValue buffer = kJsUndefined;
            if (!readValue(r, &buffer))
                return false;
            JsObject* bufferObject = jsObjectOf(buffer);
            if (bufferObject == nullptr || bufferObject->objectClass != JsObjectClass_ArrayBuffer)
                return malformed(r);
            bool typed = tag == SerialTag_TypedArray;
            bool tracking = length == kTrackingLength;
            JsBufferView view = {
                .byteOffset = size_t(offset),
                .length = tracking ? 0 : size_t(length),
                .type = JsElementType(type),
                .lengthTracking = tracking,
            };
            object = jsViewCreate(heap, typed ? realm->typedArrayPrototypes[type] : realm->dataViewPrototype,
                typed ? JsObjectClass_TypedArray : JsObjectClass_DataView, jsAs<JsInternalObject>(bufferObject), view);
            r->objects.data[slot] = object;
            break;
        }
        case SerialTag_Map:
        case SerialTag_Set: {
            bool map = tag == SerialTag_Map;
            uint32_t count = 0;
            if (!getU32(r, &count))
                return malformed(r);
            JsInternalObject* collection = jsCollectionCreate(realm, map);
            object = collection;
            remember(r, object);
            for (uint32_t i = 0; i < count; ++i) {
                PrJsValue key = kJsUndefined;
                PrJsValue value = kJsUndefined;
                if (!readValue(r, &key) || (map && !readValue(r, &value)))
                    return false;
                jsCollectionSet(collection, key, value);
            }
            break;
        }
        case SerialTag_Error: {
            uint32_t kind = 0;
            uint32_t hasMessage = 0;
            uint32_t hasStack = 0;
            JsString* message = nullptr;
            JsString* stack = nullptr;
            if (!getU32(r, &kind) || !getU32(r, &hasMessage) || kind >= countOf(kErrorKinds) ||
                    (hasMessage != 0 && !getString(r, &message)) || !getU32(r, &hasStack) ||
                    (hasStack != 0 && !getString(r, &stack)))
                return malformed(r);
            object = jsObjectCreate(heap, realm->errorPrototypes[kErrorKinds[kind]], JsObjectClass_Error);
            if (message != nullptr)
                jsDefineOwn(heap, object, jsKeyName(heap->nameMessage), jsCellValue(message), JsPropertyFlag_Hidden);
            if (stack != nullptr)
                jsSetStack(heap, object, stack);
            remember(r, object);
            // The cause may be the error itself, which the reader remembers first.
            uint32_t hasCause = 0;
            PrJsValue cause = kJsUndefined;
            if (!getU32(r, &hasCause) || (hasCause != 0 && !readValue(r, &cause)))
                return malformed(r);
            if (hasCause != 0)
                jsDefineOwn(heap, object, jsKeyName(jsNameFromText(heap, "cause")), cause, JsPropertyFlag_Hidden);
            break;
        }
        case SerialTag_Array: {
            uint32_t length = 0;
            if (!getU32(r, &length))
                return malformed(r);
            object = jsArrayCreate(heap, realm, length);
            remember(r, object);
            if (!readProperties(r, object))
                return false;
            break;
        }
        case SerialTag_Object:
            object = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
            remember(r, object);
            if (!readProperties(r, object))
                return false;
            break;
        case SerialTag_Platform: {
            uint64_t classBits = 0;
            if (!getU64(r, &classBits))
                return malformed(r);
            const PrJsHostClass* hostClass = reinterpret_cast<const PrJsHostClass*>(uintptr_t(classBits));
            uint32_t slot = remember(r, nullptr);
            PrJsValue made = kJsUndefined;
            if (!hostClass->deserializeFn(static_cast<PrJsRealm*>(realm), static_cast<PrJsSerialReader*>(r), &made))
                return false;
            object = jsObjectOf(made);
            r->objects.data[slot] = object;
            break;
        }
        default:
            return malformed(r);
    }
    *out = jsCellValue(object);
    return true;
}

bool readValue(JsSerialReader* r, PrJsValue* out) {
    // The writer nests no deeper than kMaxDepth; bytes that nest past what the native stack holds are none of its.
    return jsStackLevel(r->realm, [&] {
        SerialTag tag = 0;
        if (!getTag(r, &tag))
            return malformed(r);
        switch (tag) {
            case SerialTag_Undefined:
                *out = kJsUndefined;
                return true;
            case SerialTag_Null:
                *out = kJsNull;
                return true;
            case SerialTag_True:
            case SerialTag_False:
                *out = jsBool(tag == SerialTag_True);
                return true;
            case SerialTag_Number: {
                double number = 0;
                if (!getF64(r, &number))
                    return malformed(r);
                *out = jsNumber(number);
                return true;
            }
            case SerialTag_String: {
                JsString* string = nullptr;
                if (!getString(r, &string))
                    return malformed(r);
                *out = jsCellValue(string);
                return true;
            }
            case SerialTag_BigInt:
                return getBigInt(r, out) || malformed(r);
            case SerialTag_Reference: {
                uint32_t index = 0;
                if (!getU32(r, &index) || index >= r->objects.count || r->objects.data[index] == nullptr)
                    return malformed(r);
                *out = jsCellValue(r->objects.data[index]);
                return true;
            }
            default:
                return readObject(r, tag, out);
        }
    });
}

// Returns true if `object` is an ArrayBuffer that a serialization can transfer: one that is not detached, not shared,
// and that no key keeps from detaching.
bool transferableBuffer(JsObject* object) {
    if (object->objectClass != JsObjectClass_ArrayBuffer)
        return false;
    const JsArrayBuffer* buffer = jsAs<JsInternalObject>(object)->arrayBuffer;
    return !buffer->detached && !buffer->shared;
}

// Returns true if `object` is a platform object that a serialization can transfer (PrJsHostClass::transferableFn).
bool transferablePlatform(JsObject* object) {
    if (object->objectClass != JsObjectClass_Wrapper)
        return false;
    const JsWrapperObject* wrapper = jsAs<JsWrapperObject>(object);
    const PrJsHostClass* hostClass = wrapper->hostClass;
    return hostClass->transferableFn != nullptr && hostClass->transferableFn(wrapper->handle);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrJsSerializeStatus prJsSerialize(PrJsRealm* realm, PrJsValue value, const PrJsValue* PR_NULLABLE transfer,
        uint32_t transferCount, PrRawString* out) {
    JsSerialWriter writer = {
        .realm = realm,
        .out = {},
        .memory = {},
        .count = 0,
        .depth = 0,
        .status = PrJsSerializeStatus_Ok,
    };
    // Each transferred object is named once, and is an ArrayBuffer or a platform object that can be transferred. The
    // platform objects take the first numbers, and the buffers the next, so that the value refers to them.
    uint32_t platforms = 0;
    for (uint32_t i = 0; i < transferCount && writer.status == PrJsSerializeStatus_Ok; ++i) {
        JsObject* object = jsObjectOf(transfer[i]);
        bool platform = object != nullptr && transferablePlatform(object);
        if (object == nullptr || (!platform && !transferableBuffer(object)))
            notSerializable(&writer);
        for (uint32_t k = 0; k < i && writer.status == PrJsSerializeStatus_Ok; ++k) {
            if (jsObjectOf(transfer[k]) == object)
                notSerializable(&writer);
        }
        if (platform && writer.status == PrJsSerializeStatus_Ok) {
            *writer.memory.findOrInsert(uintptr_t(object), writer.count) = writer.count;
            ++writer.count;
            ++platforms;
        }
    }
    uint32_t buffers = 0;
    for (uint32_t i = 0; i < transferCount && writer.status == PrJsSerializeStatus_Ok; ++i) {
        JsObject* object = jsObjectOf(transfer[i]);
        if (object->objectClass != JsObjectClass_ArrayBuffer)
            continue;
        *writer.memory.findOrInsert(uintptr_t(object), writer.count) = writer.count;
        ++writer.count;
        ++buffers;
    }
    if (writer.status == PrJsSerializeStatus_Ok)
        writeValue(&writer, value);
    // What the serialization ran may have transferred or detached an object of the list, which then transfers nothing
    // (html/#structuredserializewithtransfer). A buffer transfers the contents that it has now, which what ran may have
    // written or resized.
    for (uint32_t i = 0; i < transferCount && writer.status == PrJsSerializeStatus_Ok; ++i) {
        JsObject* object = jsObjectOf(transfer[i]);
        bool buffer = object->objectClass == JsObjectClass_ArrayBuffer;
        if (buffer ? !transferableBuffer(object) : !transferablePlatform(object))
            notSerializable(&writer);
    }
    // A buffer with a detach key, as a WebAssembly.Memory's is, does not detach without it: DetachArrayBuffer throws
    // (ecma262/#sec-detacharraybuffer).
    for (uint32_t i = 0; i < transferCount && writer.status == PrJsSerializeStatus_Ok; ++i) {
        JsObject* object = jsObjectOf(transfer[i]);
        if (object->objectClass == JsObjectClass_ArrayBuffer &&
                jsAs<JsInternalObject>(object)->arrayBuffer->detachKey != nullptr) {
            jsThrow(realm, PrJsErrorKind_TypeError, "the buffer cannot be detached");
            writer.status = PrJsSerializeStatus_Threw;
        }
    }
    // The bytes begin with the transferred buffers, as they are once what ran has run.
    JsSerialWriter header = {
        .realm = realm,
        .out = {},
        .memory = {},
        .count = 0,
        .depth = 0,
        .status = PrJsSerializeStatus_Ok,
    };
    if (writer.status == PrJsSerializeStatus_Ok) {
        putU32(&header, platforms);
        putU32(&header, buffers);
        for (uint32_t i = 0; i < transferCount; ++i) {
            JsObject* object = jsObjectOf(transfer[i]);
            if (object->objectClass != JsObjectClass_ArrayBuffer)
                continue;
            const JsArrayBuffer* buffer = jsAs<JsInternalObject>(object)->arrayBuffer;
            putText(&header, {reinterpret_cast<const char*>(buffer->data), buffer->byteLength});
            putU32(&header, buffer->resizable ? 1 : 0);
            putU64(&header, buffer->maxByteLength);
        }
        putBytes(&header, writer.out.data, writer.out.size);
        writer.status = header.status;
    }
    if (writer.status == PrJsSerializeStatus_Ok) {
        *out = prTextBufferTake(&header.out);
        for (uint32_t i = 0; i < transferCount; ++i) {
            JsObject* object = jsObjectOf(transfer[i]);
            if (object->objectClass == JsObjectClass_ArrayBuffer)
                jsArrayBufferDetach(jsAs<JsInternalObject>(object));
        }
    }
    prTextBufferReset(&header.out);
    prTextBufferReset(&writer.out);
    writer.memory.reset();
    return writer.status;
}

bool prJsDeserialize(PrJsRealm* realm, PrStringView bytes, const PrJsValue* PR_NULLABLE transferred,
        uint32_t transferredCount, PrJsValue* out) {
    JsSerialReader reader = {.realm = realm, .bytes = bytes, .at = 0, .objects = {}};
    PrJsValue value = kJsUndefined;
    uint32_t platforms = 0;
    bool ok = getU32(&reader, &platforms) && platforms == transferredCount;
    for (uint32_t i = 0; ok && i < transferredCount; ++i) {
        JsObject* object = jsObjectOf(transferred[i]);
        ok = object != nullptr;
        if (ok)
            reader.objects.push(object);
    }
    if (!ok) {
        ok = jsThrow(realm, PrJsErrorKind_TypeError, "the transferred objects do not match the serialization");
    } else {
        // The transferred buffers, which the value refers to by their numbers.
        uint32_t buffers = 0;
        ok = getU32(&reader, &buffers) || malformed(&reader);
        for (uint32_t i = 0; ok && i < buffers; ++i)
            ok = readArrayBuffer(&reader) != nullptr;
        ok = ok && readValue(&reader, &value);
    }
    reader.objects.reset();
    *out = ok ? value : kJsUndefined;
    return ok;
}

void prJsSerialWriteU32(PrJsSerialWriter* writer, uint32_t value) {
    putU32(writer, value);
}

void prJsSerialWriteF64(PrJsSerialWriter* writer, double value) {
    putF64(writer, value);
}

void prJsSerialWriteText(PrJsSerialWriter* writer, PrStringView text) {
    putText(writer, text);
}

bool prJsSerialReadU32(PrJsSerialReader* reader, uint32_t* out) {
    return getU32(reader, out);
}

bool prJsSerialReadF64(PrJsSerialReader* reader, double* out) {
    return getF64(reader, out);
}

bool prJsSerialReadText(PrJsSerialReader* reader, PrStringView* out) {
    return getText(reader, out);
}

PR_ASSUME_NONNULL_END
