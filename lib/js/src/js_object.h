// Objects: shapes and the storage of own properties, and arrays' elements. Nothing here runs script, so an accessor is
// stored and found here, and called by the interpreter (js_interp.h).

#pragma once

#include "js/src/js_heap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The key of a property: an array index, or a name.
struct JsKey {
    uint32_t value;
    bool isIndex;
};

// The key of a name, and of an index.
inline JsKey jsKeyName(uint32_t name) {
    return {name, false};
}
inline JsKey jsKeyIndex(uint32_t index) {
    return {index, true};
}

// A key as the key of a table (JsHashTable): a name and an index of the same number differ, and it is never 0.
inline uint64_t jsKeyTableKey(JsKey key) {
    return (uint64_t(key.value) << 1 | (key.isIndex ? 1 : 0)) + 1;
}

// Returns the key of a string: an index if it is a canonical array index, and otherwise its name.
JsKey jsKeyOf(JsHeap* heap, const JsString* string);

// Returns the key of an element of an array-like object, whose index may be past an array's: an array index, or the
// name of the index's decimal text.
JsKey jsKeyOfIndex(JsHeap* heap, uint64_t index);

// Returns the value of a key: a name's own string or symbol, or a new string of an index's decimal text.
PrJsValue jsKeyValue(JsHeap* heap, JsKey key);

// Returns the key's text, as an error's message names it: a symbol as SymbolDescriptiveString
// (ecma262/#sec-symboldescriptivestring) writes it.
PrRawString jsKeyText(const JsHeap* heap, JsKey key);

// Returns the name that SetFunctionName (ecma262/#sec-setfunctionname) gives a function keyed by `key`: a symbol's
// description in brackets.
JsString* jsKeyFunctionName(JsHeap* heap, JsKey key);

// An own property that was found: its attributes, and where its value is. The place is valid until the object changes.
struct JsProperty {
    PrJsValue* PR_NULLABLE value;
    JsPropertyFlags flags;
};

// The size of the cell of an object of a class: its family's struct.
size_t jsObjectSize(JsObjectClass objectClass);

// The slots that an object of `objectClass` has room for in its cell unless its maker says otherwise: a plain object's
// few, which hold most objects' properties, and none for an object of another class, whose properties are rarer.
uint32_t jsObjectDefaultSlots(JsObjectClass objectClass);

// Creates an object of `objectClass` whose prototype is `proto`, in the current scope.
JsObject* jsObjectCreate(JsHeap* heap, JsObject* PR_NULLABLE proto, JsObjectClass objectClass);

// Creates an object as jsObjectCreate does, as the struct of its family.
template <typename T>
T* PR_NONNULL jsObjectCreateAs(JsHeap* heap, JsObject* PR_NULLABLE proto, JsObjectClass objectClass) {
    return jsAs<T>(jsObjectCreate(heap, proto, objectClass));
}

// Creates an object as jsObjectCreate does, in a cell laid out for `layout`, a class whose family holds at least what
// `objectClass` needs, for an object that becomes one of `layout` later, as a realm's global object becomes its
// window's wrapper.
JsObject* jsObjectCreateLaidOut(JsHeap* heap, JsObject* PR_NULLABLE proto, JsObjectClass objectClass, JsObjectClass layout);

// Creates an object as jsObjectCreateLaidOut does, with room in its cell for at least `slots` property values, and as
// many more as its size class leaves after its family's fields.
JsObject* jsObjectCreateWithSlots(JsHeap* heap, JsObject* PR_NULLABLE proto, JsObjectClass objectClass,
    JsObjectClass layout, uint32_t slots);

// Makes the named properties of a plain object in shape mode non-configurable, and non-writable too but for accessors
// if `frozen`, as SetIntegrityLevel does (ecma262/#sec-setintegritylevel), by one change of its shape, which objects
// fixed alike share. An object without a shape is left as it is.
void jsObjectFixShape(JsHeap* heap, JsObject* object, bool frozen);

// Gives a full object's slots room for more: they move apart from its cell, or grow there.
void jsObjectGrowSlots(JsObject* object);

// Appends a value to an object's slots, for a property that its shape's next transition adds.
inline void jsObjectPushSlot(JsObject* object, PrJsValue value) {
    if (object->slotCount == object->slotCapacity)
        jsObjectGrowSlots(object);
    object->slots[object->slotCount++] = value;
}

// Frees the slots that an object allocated apart from its cell, and empties them, as its finalizer and its move to a
// dictionary do.
void jsObjectFreeSlots(JsObject* object);

// Sets an object's prototype. The prototype becomes watched for the property caches (JsObject::cacheWatched), and
// replacing the prototype of a watched object invalidates them.
void jsObjectSetProto(JsHeap* heap, JsObject* object, JsObject* PR_NULLABLE proto);

// ArrayCreate (ecma262/#sec-arraycreate). Creates an array of `length` holes.
JsArrayObject* jsArrayCreate(JsHeap* heap, JsRealm* realm, uint32_t length);

// Free the lookup structures of a dictionary or a shape chain (JsPropertyStore::dictionaryIndex, JsShape::table).
void jsObjectDropDictionaryIndex(JsObject* object);
void jsShapeDropTable(JsShape* shape);

// A transition's key in its shape's index (JsShape::transitionIndex): its name and flags, never 0.
inline uint64_t jsTransitionKey(uint32_t name, JsPropertyFlags flags) {
    return (uint64_t(name) << 8 | flags) + 1;
}

// Rebuilds a shape's index of its transitions after they changed, or drops it for a shape with few enough to scan.
void jsShapeIndexTransitions(JsShape* shape);

// Frees an object's store of indexed and dictionary properties, as the object is freed.
void jsObjectFreeStore(JsObject* object);

// An object's indexed properties in no order, and the named properties of its dictionary, which are empty if it has
// none.
const RawArray<JsIndexedEntry>& jsObjectIndexed(const JsObject* object);
const RawArray<JsDictionaryEntry>& jsObjectDictionary(const JsObject* object);

// Finds an own property. An array's index is an element, a String object's index is a code unit, which has no place,
// and the result's value is null if there is no such property.
JsProperty jsFindOwn(JsHeap* heap, JsObject* object, JsKey key);

// Adds or replaces an own property, with `flags`. A key past an array's length extends it.
void jsDefineOwn(JsHeap* heap, JsObject* object, JsKey key, PrJsValue value, JsPropertyFlags flags);

// Adds `from`'s own named properties to `to`, in their order, with their attributes and their values, as objects that
// take a template's properties share them. `from` holds its properties in its shape, as an object out of dictionary
// mode does.
void jsCopyOwnNamed(JsHeap* heap, const JsObject* from, JsObject* to);

// Removes an own property. Returns false if it is not configurable.
bool jsDeleteOwn(JsHeap* heap, JsObject* object, JsKey key);

// ArraySetLength (ecma262/#sec-arraysetlength). Sets an array's length, removing the elements past it.
void jsArraySetLength(JsObject* object, uint32_t length);

// Shortens an array to `length`, deleting its elements from the last, until an element that cannot be deleted stops it
// just past that element. Returns true if it reached `length`.
bool jsArrayShrink(JsObject* object, uint32_t length);

// Appends an element to an array.
void jsArrayPush(JsObject* object, PrJsValue value);

// Returns true if no object on the chain from `proto` can hold an index of its own, or answer one as a typed array, a
// String object, a host collection or a proxy does, so that an array's element that is missing reaches nothing there.
bool jsHoldsNoIndices(const JsObject* PR_NULLABLE proto);

// Writes element `index` of an array as OrdinarySet (ecma262/#sec-ordinaryset) would, where its storage alone decides
// the write: a dense element takes the value, and a hole or the end of the dense elements gains it as a new element,
// where the array may gain one, no indexed property holds the index, and nothing on its prototype chain answers it.
// Returns false, having written nothing, where the write needs the ordinary steps.
bool jsArrayWriteElement(JsObject* object, uint32_t index, PrJsValue value);

// Returns true if every index of the array is one of its dense elements, which are data properties with the default
// attributes or holes, the array can gain elements and change its length, and nothing on its prototype chain answers an
// index. The steps that read, write, move and delete its elements then run no script and do no more than its storage
// does: a hole moves as a hole, since HasProperty finds nothing at it and the steps delete the element where it lands.
bool jsArrayElementsAreStorage(const JsObject* object);

// Which of an object's own keys to list: its indices and its names that are strings, its symbols, and only those that
// are enumerable.
enum {
    JsKeyFilter_Strings = 1 << 0,
    JsKeyFilter_Symbols = 1 << 1,
    JsKeyFilter_Enumerable = 1 << 2,
    JsKeyFilter_All = JsKeyFilter_Strings | JsKeyFilter_Symbols,
};
typedef uint8_t JsKeyFilter;

// Appends the keys of the object's own properties that `filter` asks for, in the order that OrdinaryOwnPropertyKeys
// (ecma262/#sec-ordinaryownpropertykeys) lists them: indices ascending, then names in the order they were added, then
// symbols in the order they were added.
void jsOwnKeys(JsHeap* heap, JsObject* object, JsKeyFilter filter, RawArray<JsKey>* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
