// Objects: shapes and the storage of own properties, and arrays' elements.

#include "js/src/js_object.h"

#include "pr/alloc.h"
#include "pr/integer.h"
#include "pr/memory.h"
#include "pr/search.h"
#include "pr/sort.h"

#include "js/src/js_typed_array.h"

namespace pr_impl {

namespace {

// The most properties that a shape chain holds. An object that gains more goes to dictionary mode, whose lookups do not
// walk a chain.
constexpr uint32_t kMaxShapeCount = 64;

// The fewest properties of a shape chain, or entries of a dictionary, that get a lookup table. A shorter one is
// scanned, which costs less than hashing.
constexpr uint32_t kMinTableCount = 8;

// The most holes that setting an element may open between an array's dense elements and itself: as many as the elements
// that are there, and a few for an array of few, up to a bound. An element farther out is an indexed property, so that
// dense elements stay at least about half full.
constexpr uint32_t kMinElementGap = 64;
constexpr uint32_t kMaxElementGap = 4096;

uint32_t elementGap(uint32_t count) {
    if (count < kMinElementGap)
        return kMinElementGap;
    return count < kMaxElementGap ? count : kMaxElementGap;
}

// The longest length set ahead of an array's elements, as new Array(n) and a length that script sets do, below which a
// write keeps the elements dense, holes and all, so that filling them in any order keeps them dense. The holes are made
// as a write reaches them, not when the length is set.
constexpr uint32_t kMaxPresetElements = 1u << 20;

// The store of an object's indexed and dictionary properties, which this makes if it has none.
JsPropertyStore* storeOf(JsObject* object) {
    if (object->store == nullptr)
        object->store = allocZeroed<JsPropertyStore>();
    return object->store;
}

// The object's indexed properties and its dictionary, which are empty for an object without a store.
const RawArray<JsIndexedEntry>& indexedOf(const JsObject* object) {
    static const RawArray<JsIndexedEntry> empty{};
    return object->store != nullptr ? object->store->indexed : empty;
}
const RawArray<JsDictionaryEntry>& dictionaryOf(const JsObject* object) {
    static const RawArray<JsDictionaryEntry> empty{};
    return object->store != nullptr ? object->store->dictionary : empty;
}

// The transitions past which a shape keeps an index of them, which fewer find by a scan.
constexpr uint32_t kTransitionScan = 8;

JsShape* emptyShape(JsHeap* heap) {
    if (heap->emptyShape == nullptr) {
        JsShape* shape = static_cast<JsShape*>(jsAllocate(heap, JsCellKind_Shape, sizeof(JsShape)));
        shape->name = kJsNone;
        heap->emptyShape = shape;
    }
    return heap->emptyShape;
}

JsShape* shapeWith(JsHeap* heap, JsShape* shape, uint32_t name, JsPropertyFlags flags) {
    if (shape->transitionIndex != nullptr) {
        uint32_t found = shape->transitionIndex->find(jsTransitionKey(name, flags));
        if (found != kArrayMissing)
            return shape->transitions.data[shape->transitionIndex->values.data[found]].shape;
    } else {
        for (uint32_t i = 0; i < shape->transitions.count; ++i) {
            const JsTransition& transition = shape->transitions.data[i];
            if (transition.name == name && transition.flags == flags)
                return transition.shape;
        }
    }
    JsShape* next = static_cast<JsShape*>(jsAllocate(heap, JsCellKind_Shape, sizeof(JsShape)));
    jsWriteBarrier(shape);
    next->parent = shape;
    next->name = name;
    next->slot = shape->count;
    next->count = shape->count + 1;
    next->flags = flags;
    shape->transitions.push({name, flags, next});
    if (shape->transitionIndex != nullptr)
        *shape->transitionIndex->findOrInsert(jsTransitionKey(name, flags), 0) = shape->transitions.count - 1;
    else if (shape->transitions.count > kTransitionScan)
        jsShapeIndexTransitions(shape);
    return next;
}

// Returns the chain of `shape` with the flags of the property `name` changed to `flags`: the chain to the property's
// parent, then the property with its flags, then the properties after it as they were, each by its transition, so that
// objects whose properties change alike share their shapes, and each property keeps its slot.
JsShape* shapeWithFlags(JsHeap* heap, JsShape* shape, uint32_t name, JsPropertyFlags flags) {
    RawArray<JsShape*> after{};
    JsShape* at = shape;
    while (at->name != name) {
        after.push(at);
        at = at->parent;
    }
    JsShape* rebuilt = shapeWith(heap, at->parent, name, flags);
    for (uint32_t i = after.count; i-- > 0;)
        rebuilt = shapeWith(heap, rebuilt, after.data[i]->name, after.data[i]->flags);
    after.reset();
    return rebuilt;
}

// Returns the lookup table of a long shape chain, which this builds on the first call.
JsShapeTable* shapeTable(JsShape* shape) {
    if (shape->table != nullptr)
        return shape->table;
    JsShapeTable* table = allocZeroed<JsShapeTable>();
    table->flags.resize(shape->count);
    for (JsShape* link = shape; link->name != kJsNone; link = link->parent) {
        *table->slots.findOrInsert(uintptr_t(link->name) + 1, link->slot) = link->slot;
        table->flags.data[link->slot] = link->flags;
    }
    shape->table = table;
    return table;
}

// Returns the index of a long dictionary, which this builds on the first call after the index was dropped.
JsHashTable* dictionaryIndex(JsObject* object) {
    JsPropertyStore* store = storeOf(object);
    if (store->dictionaryIndex != nullptr)
        return store->dictionaryIndex;
    JsHashTable* index = allocZeroed<JsHashTable>();
    for (uint32_t i = 0; i < store->dictionary.count; ++i) {
        if (store->dictionary.data[i].name != kJsNone)
            *index->findOrInsert(uintptr_t(store->dictionary.data[i].name) + 1, i) = i;
    }
    store->dictionaryIndex = index;
    return index;
}

// Removes a dictionary's named property: its entry becomes a hole, which leaves its index, and the entries close up
// once the holes are half of them.
void removeNamed(JsObject* object, uint32_t name) {
    JsPropertyStore* store = object->store;
    RawArray<JsDictionaryEntry>& dictionary = store->dictionary;
    uint32_t at = kArrayMissing;
    if (store->dictionaryIndex != nullptr) {
        uint32_t found = store->dictionaryIndex->find(uintptr_t(name) + 1);
        if (found != kArrayMissing)
            at = store->dictionaryIndex->values.data[found];
    } else {
        for (uint32_t i = 0; i < dictionary.count && at == kArrayMissing; ++i) {
            if (dictionary.data[i].name == name)
                at = i;
        }
    }
    if (at == kArrayMissing)
        return;
    dictionary.data[at] = {kJsNone, 0, kJsUndefined};
    ++store->dictionaryHoles;
    if (store->dictionaryIndex != nullptr)
        store->dictionaryIndex->remove(uintptr_t(name) + 1);
    if (store->dictionaryHoles * 2 < dictionary.count)
        return;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < dictionary.count; ++i) {
        if (dictionary.data[i].name != kJsNone)
            dictionary.data[kept++] = dictionary.data[i];
    }
    dictionary.count = kept;
    store->dictionaryHoles = 0;
    jsObjectDropDictionaryIndex(object);
}

// Moves an object's named properties from its shape to a dictionary, where they can change attributes and be removed.
void toDictionary(JsObject* object) {
    if (object->shape == nullptr)
        return;
    RawArray<JsDictionaryEntry> entries{};
    entries.resize(object->shape->count);
    for (JsShape* shape = object->shape; shape != nullptr && shape->name != kJsNone; shape = shape->parent)
        entries.data[shape->slot] = {shape->name, shape->flags, object->slots[shape->slot]};
    JsPropertyStore* store = storeOf(object);
    store->dictionary.reset();
    store->dictionary = entries;
    store->dictionaryHoles = 0;
    jsObjectFreeSlots(object);
    object->shape = nullptr;
}

JsProperty findNamed(JsObject* object, uint32_t name) {
    if (object->shape != nullptr && object->shape->count >= kMinTableCount) {
        JsShapeTable* table = shapeTable(object->shape);
        uint32_t found = table->slots.find(uintptr_t(name) + 1);
        if (found == kArrayMissing)
            return {};
        uint32_t slot = table->slots.values.data[found];
        return {&object->slots[slot], table->flags.data[slot]};
    }
    if (object->shape == nullptr && dictionaryOf(object).count >= kMinTableCount) {
        JsHashTable* index = dictionaryIndex(object);
        uint32_t found = index->find(uintptr_t(name) + 1);
        if (found == kArrayMissing)
            return {};
        JsDictionaryEntry& entry = object->store->dictionary.data[index->values.data[found]];
        return {&entry.value, entry.flags};
    }
    if (object->shape != nullptr) {
        for (JsShape* shape = object->shape; shape->name != kJsNone; shape = shape->parent) {
            if (shape->name == name)
                return {&object->slots[shape->slot], shape->flags};
        }
        return {};
    }
    if (object->store == nullptr)
        return {};
    for (uint32_t i = 0; i < object->store->dictionary.count; ++i) {
        JsDictionaryEntry& entry = object->store->dictionary.data[i];
        if (entry.name == name)
            return {&entry.value, entry.flags};
    }
    return {};
}

void defineNamed(JsHeap* heap, JsObject* object, uint32_t name, PrJsValue value, JsPropertyFlags flags) {
    jsWriteBarrier(object);
    JsProperty found = findNamed(object, name);
    if (found.value != nullptr && found.flags == flags) {
        *found.value = value;
        return;
    }
    if (object->cacheWatched)
        ++heap->cacheEpoch;
    // A property that changes its attributes takes a shape of its own, as a frozen object's do.
    if (found.value != nullptr && object->shape != nullptr) {
        object->shape = shapeWithFlags(heap, object->shape, name, flags);
        *found.value = value;
        return;
    }
    if (object->shape != nullptr && object->shape->count >= kMaxShapeCount)
        toDictionary(object);
    if (object->shape == nullptr) {
        JsProperty existing = findNamed(object, name);
        if (existing.value != nullptr) {
            JsDictionaryEntry* entry = reinterpret_cast<JsDictionaryEntry*>(
                reinterpret_cast<char*>(existing.value) - offsetof(JsDictionaryEntry, value));
            entry->value = value;
            entry->flags = flags;
            return;
        }
        JsPropertyStore* store = storeOf(object);
        if (store->dictionaryIndex != nullptr)
            *store->dictionaryIndex->findOrInsert(uintptr_t(name) + 1, store->dictionary.count) =
                store->dictionary.count;
        store->dictionary.push({name, flags, value});
        return;
    }
    object->shape = shapeWith(heap, object->shape, name, flags);
    jsObjectPushSlot(object, value);
}

// The indexed properties past which a store keeps an index of them, which fewer find by a scan.
constexpr uint32_t kIndexedScan = 8;

// The key of an indexed property's index in the store's index, which holds no key 0.
uint64_t indexedKey(uint32_t index) {
    return uint64_t(index) + 1;
}

// Builds the store's index of its indexed properties' positions, which it keeps from now on.
void buildIndexedIndex(JsPropertyStore* store) {
    if (store->indexedIndex == nullptr)
        store->indexedIndex = allocZeroed<JsHashTable>();
    store->indexedIndex->clear();
    for (uint32_t i = 0; i < store->indexed.count; ++i)
        *store->indexedIndex->findOrInsert(indexedKey(store->indexed.data[i].index), 0) = i;
}

// Returns the position of the object's indexed property `index`, and whether it is there.
uint32_t findIndexed(const JsObject* object, uint32_t index, bool* found) {
    *found = false;
    const JsPropertyStore* store = object->store;
    if (store == nullptr)
        return 0;
    if (store->indexedIndex != nullptr) {
        uint32_t slot = store->indexedIndex->find(indexedKey(index));
        *found = slot != kArrayMissing;
        return *found ? store->indexedIndex->values.data[slot] : 0;
    }
    for (uint32_t i = 0; i < store->indexed.count; ++i) {
        if (store->indexed.data[i].index == index) {
            *found = true;
            return i;
        }
    }
    return 0;
}

void defineIndexed(JsObject* object, uint32_t index, PrJsValue value, JsPropertyFlags flags) {
    jsWriteBarrier(object);
    bool found = false;
    uint32_t at = findIndexed(object, index, &found);
    JsPropertyStore* store = storeOf(object);
    RawArray<JsIndexedEntry>& indexed = store->indexed;
    if (found) {
        indexed.data[at].value = value;
        indexed.data[at].flags = flags;
        return;
    }
    // A property past the last keeps the entries sorted, as properties added in order are.
    store->indexedSorted = indexed.count == 0 || (store->indexedSorted && indexed.last().index < index);
    indexed.push({index, flags, value});
    if (store->indexedIndex != nullptr)
        *store->indexedIndex->findOrInsert(indexedKey(index), 0) = indexed.count - 1;
    else if (indexed.count > kIndexedScan)
        buildIndexedIndex(store);
}

// Removes the indexed property at `at`, whose place the last takes.
void removeIndexed(JsPropertyStore* store, uint32_t at) {
    RawArray<JsIndexedEntry>& indexed = store->indexed;
    uint32_t last = indexed.count - 1;
    if (store->indexedIndex != nullptr)
        store->indexedIndex->remove(indexedKey(indexed.data[at].index));
    if (at != last) {
        indexed.data[at] = indexed.data[last];
        store->indexedSorted = false;
        if (store->indexedIndex != nullptr)
            *store->indexedIndex->findOrInsert(indexedKey(indexed.data[at].index), 0) = at;
    }
    --indexed.count;
}

// Sorts the object's indexed properties by ascending index, if they are not.
void sortIndexed(const JsObject* object) {
    JsPropertyStore* store = object->store;
    if (store == nullptr || store->indexedSorted)
        return;
    stableSortItems(store->indexed.span(),
        [](const JsIndexedEntry& a, const JsIndexedEntry& b) { return a.index < b.index; });
    store->indexedSorted = true;
    if (store->indexedIndex != nullptr)
        buildIndexedIndex(store);
}

// Appends an object's own indices: a String object's code units, a typed array's elements, and its elements and indexed
// properties ascending.
void ownIndices(JsObject* object, bool enumerableOnly, RawArray<JsKey>* out) {
    if (object->objectClass == JsObjectClass_String) {
        const JsString* string = jsStringOf(jsAs<JsInternalObject>(object)->primitive);
        for (uint32_t i = 0; string != nullptr && i < string->length; ++i)
            out->push(jsKeyIndex(i));
    }
    if (object->objectClass == JsObjectClass_TypedArray) {
        size_t length = jsTypedArrayLength(jsAs<JsInternalObject>(object));
        for (size_t i = 0; i < length; ++i)
            out->push(jsKeyIndex(uint32_t(i)));
    }
    // The indices ascending, merged from the dense elements and the indexed properties, which hold no index in common.
    const JsArrayObject* array = object->objectClass == JsObjectClass_Array ? jsAs<JsArrayObject>(object) : nullptr;
    uint32_t dense = array != nullptr ? array->elements.count : 0;
    sortIndexed(object);
    const RawArray<JsIndexedEntry>& indexed = indexedOf(object);
    uint32_t i = 0;
    uint32_t j = 0;
    while (i < dense || j < indexed.count) {
        if (j == indexed.count || (i < dense && i < indexed.data[j].index)) {
            if (!jsIsHole(array->elements.data[i]))
                out->push(jsKeyIndex(i));
            ++i;
            continue;
        }
        const JsIndexedEntry& entry = indexed.data[j++];
        if (!enumerableOnly || (entry.flags & JsPropertyFlag_Enumerable) != 0)
            out->push(jsKeyIndex(entry.index));
    }
}

// Appends an object's own names that are symbols, or that are strings, in the order they were added. Returns true if a
// name is listed among the symbols or the strings: a private name never is.
bool listedName(const JsHeap* heap, uint32_t name, bool symbols) {
    if (!jsNameIsSymbol(name))
        return !symbols;
    return symbols && !jsNameSymbol(heap, name)->isPrivate;
}

void ownNames(const JsHeap* heap, JsObject* object, bool enumerableOnly, bool symbols, RawArray<JsKey>* out) {
    if (object->shape != nullptr) {
        // The chain runs from the last property added, so each name goes to its slot, and those left out are then
        // removed.
        uint32_t first = out->count;
        out->resize(first + object->shape->count);
        for (JsShape* shape = object->shape; shape->name != kJsNone; shape = shape->parent) {
            bool listed = (!enumerableOnly || (shape->flags & JsPropertyFlag_Enumerable) != 0) &&
                listedName(heap, shape->name, symbols);
            out->data[first + shape->slot] = jsKeyName(listed ? shape->name : kJsNone);
        }
        uint32_t at = first;
        for (uint32_t k = first; k < out->count; ++k) {
            if (out->data[k].value != kJsNone)
                out->data[at++] = out->data[k];
        }
        out->count = at;
        return;
    }
    const RawArray<JsDictionaryEntry>& dictionary = dictionaryOf(object);
    for (uint32_t k = 0; k < dictionary.count; ++k) {
        const JsDictionaryEntry& entry = dictionary.data[k];
        if (entry.name == kJsNone)
            continue;
        if ((!enumerableOnly || (entry.flags & JsPropertyFlag_Enumerable) != 0) && listedName(heap, entry.name, symbols))
            out->push(jsKeyName(entry.name));
    }
}

// The environment slot that holds a mapped arguments object's element `index`, or null for an element that is not
// mapped.
PrJsValue* PR_NULLABLE mappedSlot(JsObject* object, uint32_t index) {
    if (object->objectClass != JsObjectClass_MappedArguments)
        return nullptr;
    JsInternalObject* arguments = jsAs<JsInternalObject>(object);
    if (index >= arguments->elements.count || !jsIsNumber(arguments->elements.data[index]))
        return nullptr;
    return &arguments->environment->variables.data[uint32_t(jsNumberOf(arguments->elements.data[index]))];
}

// Ends the mapping of a mapped arguments object's element `index` to its parameter.
void unmap(JsObject* object, uint32_t index) {
    jsAs<JsInternalObject>(object)->elements.data[index] = kJsHole;
}

} // namespace

JsKey jsKeyOf(JsHeap* heap, const JsString* string) {
    uint32_t index = 0;
    if (jsStringIsIndex(string, &index))
        return jsKeyIndex(index);
    return jsKeyName(jsName(heap, string));
}

JsKey jsKeyOfIndex(JsHeap* heap, uint64_t index) {
    if (index < 0xffffffffu)
        return jsKeyIndex(uint32_t(index));
    char digits[kPrU64TextMaxBytes];
    return jsKeyName(jsNameFromText(heap, {digits, prU64FormatDecimal(index, digits)}));
}

PrJsValue jsKeyValue(JsHeap* heap, JsKey key) {
    if (!key.isIndex && jsNameIsSymbol(key.value))
        return jsCellValue(jsNameSymbol(heap, key.value));
    if (!key.isIndex)
        return jsCellValue(jsNameString(heap, key.value));
    char digits[16];
    size_t size = prU64FormatDecimal(key.value, digits);
    return jsCellValue(jsStringFromText(heap, {digits, size}));
}

PrRawString jsKeyText(const JsHeap* heap, JsKey key) {
    if (key.isIndex) {
        char digits[16];
        return prRawStringCopy({digits, prU64FormatDecimal(key.value, digits)});
    }
    if (!jsNameIsSymbol(key.value))
        return prRawStringCopy(jsStringView(jsNameString(heap, key.value)));
    const JsSymbol* symbol = jsNameSymbol(heap, key.value);
    PrRawString text = prRawStringCopy("Symbol(");
    if (symbol->description != nullptr) {
        PrStringView description = jsStringView(symbol->description);
        prRawStringAppend(&text, description);
    }
    prRawStringAppend(&text, ")");
    return text;
}

JsString* jsKeyFunctionName(JsHeap* heap, JsKey key) {
    if (key.isIndex || !jsNameIsSymbol(key.value))
        return jsStringOf(jsKeyValue(heap, key));
    const JsSymbol* symbol = jsNameSymbol(heap, key.value);
    if (symbol->description == nullptr)
        return jsStringFromText(heap, "");
    // A private name's description is its name, "#name".
    if (symbol->isPrivate)
        return symbol->description;
    return jsStringAffix(heap, "[", symbol->description, "]");
}

size_t jsObjectSize(JsObjectClass objectClass) {
    if (JsArrayObject::holds(objectClass))
        return sizeof(JsArrayObject);
    if (JsFunctionObject::holds(objectClass))
        return sizeof(JsFunctionObject);
    if (JsNativeObject::holds(objectClass))
        return sizeof(JsNativeObject);
    if (JsBoundObject::holds(objectClass))
        return sizeof(JsBoundObject);
    if (JsWrapperObject::holds(objectClass))
        return sizeof(JsWrapperObject);
    if (JsInternalObject::holds(objectClass))
        return sizeof(JsInternalObject);
    return sizeof(JsObject);
}

uint32_t jsObjectDefaultSlots(JsObjectClass objectClass) {
    return objectClass == JsObjectClass_Plain ? 4 : 0;
}

JsObject* jsObjectCreate(JsHeap* heap, JsObject* PR_NULLABLE proto, JsObjectClass objectClass) {
    return jsObjectCreateWithSlots(heap, proto, objectClass, objectClass, jsObjectDefaultSlots(objectClass));
}

JsObject* jsObjectCreateLaidOut(JsHeap* heap, JsObject* PR_NULLABLE proto, JsObjectClass objectClass, JsObjectClass layout) {
    return jsObjectCreateWithSlots(heap, proto, objectClass, layout, jsObjectDefaultSlots(objectClass));
}

JsObject* jsObjectCreateWithSlots(JsHeap* heap, JsObject* PR_NULLABLE proto, JsObjectClass objectClass,
        JsObjectClass layout, uint32_t slots) {
    PR_ASSERT(jsObjectSize(layout) >= jsObjectSize(objectClass));
    JsShape* shape = emptyShape(heap);
    size_t family = jsObjectSize(layout);
    size_t size = slots == 0 ? family : jsCellSize(family + size_t(slots) * sizeof(PrJsValue));
    JsObject* object = static_cast<JsObject*>(jsAllocate(heap, JsCellKind_Object, size));
    if (size > family) {
        object->slots = reinterpret_cast<PrJsValue*>(reinterpret_cast<uint8_t*>(object) + family);
        object->slotCapacity = uint32_t((size - family) / sizeof(PrJsValue));
    }
    object->objectClass = objectClass;
    object->extensible = true;
    object->shape = shape;
    jsObjectSetProto(heap, object, proto);
    return object;
}

// The capacity doubles, from four.
void jsObjectFixShape(JsHeap* heap, JsObject* object, bool frozen) {
    if (object->shape == nullptr || object->objectClass != JsObjectClass_Plain)
        return;
    if (object->cacheWatched)
        ++heap->cacheEpoch;
    RawArray<JsShape*> chain{};
    for (JsShape* shape = object->shape; shape->name != kJsNone; shape = shape->parent)
        chain.push(shape);
    JsShape* rebuilt = emptyShape(heap);
    for (uint32_t i = chain.count; i-- > 0;) {
        JsPropertyFlags flags = chain.data[i]->flags & ~JsPropertyFlag_Configurable;
        if (frozen && (flags & JsPropertyFlag_Accessor) == 0)
            flags &= ~JsPropertyFlag_Writable;
        rebuilt = shapeWith(heap, rebuilt, chain.data[i]->name, flags);
    }
    chain.reset();
    jsWriteBarrier(object);
    object->shape = rebuilt;
}

void jsObjectGrowSlots(JsObject* object) {
    uint32_t capacity = object->slotCapacity < 4 ? 4 : object->slotCapacity * 2;
    size_t bytes = size_t(capacity) * sizeof(PrJsValue);
    PrJsValue* slots = nullptr;
    if (object->slotsApart) {
        slots = static_cast<PrJsValue*>(prMemoryRealloc(object->slots, bytes));
    } else {
        slots = static_cast<PrJsValue*>(prMemoryAlloc(bytes));
        if (object->slotCount != 0)
            prMemCopy(slots, object->slots, size_t(object->slotCount) * sizeof(PrJsValue));
    }
    object->slots = slots;
    object->slotCapacity = capacity;
    object->slotsApart = true;
}

void jsObjectFreeSlots(JsObject* object) {
    if (object->slotsApart) {
        prMemoryFree(object->slots);
        object->slots = nullptr;
        object->slotCapacity = 0;
        object->slotsApart = false;
    }
    object->slotCount = 0;
}

void jsObjectSetProto(JsHeap* heap, JsObject* object, JsObject* PR_NULLABLE proto) {
    jsWriteBarrier(object);
    if (object->cacheWatched && object->proto != proto)
        ++heap->cacheEpoch;
    if (proto != nullptr)
        proto->cacheWatched = true;
    object->proto = proto;
}

JsArrayObject* jsArrayCreate(JsHeap* heap, JsRealm* realm, uint32_t length) {
    JsArrayObject* array = jsAs<JsArrayObject>(jsObjectCreate(heap, realm->arrayPrototype, JsObjectClass_Array));
    jsArraySetLength(array, length);
    return array;
}

void jsObjectDropDictionaryIndex(JsObject* object) {
    if (object->store == nullptr || object->store->dictionaryIndex == nullptr)
        return;
    object->store->dictionaryIndex->reset();
    prMemoryFree(object->store->dictionaryIndex);
    object->store->dictionaryIndex = nullptr;
}

void jsShapeDropTable(JsShape* shape) {
    if (shape->table == nullptr)
        return;
    shape->table->slots.reset();
    shape->table->flags.reset();
    prMemoryFree(shape->table);
    shape->table = nullptr;
}

void jsShapeIndexTransitions(JsShape* shape) {
    if (shape->transitions.count <= kTransitionScan) {
        if (shape->transitionIndex != nullptr) {
            shape->transitionIndex->reset();
            prMemoryFree(shape->transitionIndex);
            shape->transitionIndex = nullptr;
        }
        return;
    }
    if (shape->transitionIndex == nullptr)
        shape->transitionIndex = allocZeroed<JsHashTable>();
    shape->transitionIndex->clear();
    for (uint32_t i = 0; i < shape->transitions.count; ++i) {
        const JsTransition& transition = shape->transitions.data[i];
        *shape->transitionIndex->findOrInsert(jsTransitionKey(transition.name, transition.flags), 0) = i;
    }
}

void jsObjectFreeStore(JsObject* object) {
    JsPropertyStore* store = object->store;
    if (store == nullptr)
        return;
    jsObjectDropDictionaryIndex(object);
    store->indexed.reset();
    if (store->indexedIndex != nullptr) {
        store->indexedIndex->reset();
        prMemoryFree(store->indexedIndex);
    }
    store->dictionary.reset();
    prMemoryFree(store);
    object->store = nullptr;
}

const RawArray<JsIndexedEntry>& jsObjectIndexed(const JsObject* object) {
    return indexedOf(object);
}

const RawArray<JsDictionaryEntry>& jsObjectDictionary(const JsObject* object) {
    return dictionaryOf(object);
}

JsProperty jsFindOwn(JsHeap* heap, JsObject* object, JsKey key) {
    (void)heap;
    if (!key.isIndex)
        return findNamed(object, key.value);
    if (object->objectClass == JsObjectClass_Array) {
        JsArrayObject* array = jsAs<JsArrayObject>(object);
        if (key.value < array->elements.count && !jsIsHole(array->elements.data[key.value]))
            return {&array->elements.data[key.value], JsPropertyFlag_Default};
        if (key.value >= array->length)
            return {};
    }
    if (object->objectClass == JsObjectClass_String) {
        const JsString* string = jsStringOf(jsAs<JsInternalObject>(object)->primitive);
        if (string != nullptr && key.value < string->length)
            return {nullptr, JsPropertyFlag_Enumerable};
    }
    bool found = false;
    uint32_t at = findIndexed(object, key.value, &found);
    if (!found)
        return {};
    JsIndexedEntry& entry = object->store->indexed.data[at];
    // A mapped element's value is its parameter's, which reading and writing the property reach.
    if (PrJsValue* slot = mappedSlot(object, key.value))
        return {slot, entry.flags};
    return {&entry.value, entry.flags};
}

void jsDefineOwn(JsHeap* heap, JsObject* object, JsKey key, PrJsValue value, JsPropertyFlags flags) {
    jsWriteBarrier(object);
    if (!key.isIndex) {
        defineNamed(heap, object, key.value, value, flags);
        return;
    }
    if (object->objectClass == JsObjectClass_Array) {
        JsArrayObject* array = jsAs<JsArrayObject>(object);
        uint32_t length = array->length;
        if (key.value >= array->length)
            array->length = key.value + 1;
        // An index that is already an indexed property stays one, so that a key has one place.
        bool indexed = false;
        findIndexed(object, key.value, &indexed);
        // An element near the dense ones joins them, as does one below a length that script set ahead of them, as new
        // Array(n) does, while the array has no indexed property: written in any order, they stay dense.
        bool preset = key.value < length && length <= kMaxPresetElements && indexedOf(object).count == 0;
        bool near = key.value <= array->elements.count + elementGap(array->elements.count);
        if (flags == JsPropertyFlag_Default && !indexed && (near || preset)) {
            if (key.value >= array->elements.count) {
                uint32_t old = array->elements.count;
                array->elements.resize(key.value + 1);
                for (uint32_t i = old; i < key.value; ++i)
                    array->elements.data[i] = kJsHole;
            }
            array->elements.data[key.value] = value;
            return;
        }
        // An element that is not dense, or has other attributes, is an indexed property.
        if (key.value < array->elements.count)
            array->elements.data[key.value] = kJsHole;
    }
    // A mapped element's parameter takes the value that it is defined with, and an accessor or a value that cannot be
    // written ends the mapping ([[DefineOwnProperty]] of ecma262/#sec-arguments-exotic-objects).
    if (PrJsValue* slot = mappedSlot(object, key.value)) {
        if ((flags & JsPropertyFlag_Accessor) == 0) {
            jsWriteBarrier(jsAs<JsInternalObject>(object)->environment);
            *slot = value;
        }
        if ((flags & JsPropertyFlag_Accessor) != 0 || (flags & JsPropertyFlag_Writable) == 0)
            unmap(object, key.value);
    }
    defineIndexed(object, key.value, value, flags);
}

void jsCopyOwnNamed(JsHeap* heap, const JsObject* from, JsObject* to) {
    PR_ASSERT(from->shape != nullptr);
    RawArray<const JsShape*> chain{};
    for (const JsShape* shape = from->shape; shape != nullptr && shape->name != kJsNone; shape = shape->parent)
        chain.push(shape);
    for (uint32_t i = chain.count; i-- != 0;) {
        const JsShape* shape = chain.data[i];
        jsDefineOwn(heap, to, jsKeyName(shape->name), from->slots[shape->slot], shape->flags);
    }
    chain.reset();
}

bool jsDeleteOwn(JsHeap* heap, JsObject* object, JsKey key) {
    (void)heap;
    if (key.isIndex) {
        // A String object's indices of its string cannot be configured (ecma262/#sec-string-exotic-objects).
        if (object->objectClass == JsObjectClass_String) {
            const JsString* string = jsStringOf(jsAs<JsInternalObject>(object)->primitive);
            if (string != nullptr && key.value < string->length)
                return false;
        }
        if (object->objectClass == JsObjectClass_Array) {
            JsArrayObject* array = jsAs<JsArrayObject>(object);
            if (key.value < array->elements.count && !jsIsHole(array->elements.data[key.value])) {
                array->elements.data[key.value] = kJsHole;
                return true;
            }
        }
        bool found = false;
        uint32_t at = findIndexed(object, key.value, &found);
        if (!found)
            return true;
        if ((object->store->indexed.data[at].flags & JsPropertyFlag_Configurable) == 0)
            return false;
        removeIndexed(object->store, at);
        if (mappedSlot(object, key.value) != nullptr)
            unmap(object, key.value);
        return true;
    }
    JsProperty found = findNamed(object, key.value);
    if (found.value == nullptr)
        return true;
    if ((found.flags & JsPropertyFlag_Configurable) == 0)
        return false;
    toDictionary(object);
    removeNamed(object, key.value);
    if (object->cacheWatched)
        ++heap->cacheEpoch;
    return true;
}

void jsArraySetLength(JsObject* object, uint32_t length) {
    JsArrayObject* array = jsAs<JsArrayObject>(object);
    if (length < array->elements.count) {
        array->elements.count = length;
    } else if (length <= array->elements.count + elementGap(array->elements.count)) {
        uint32_t old = array->elements.count;
        array->elements.resize(length);
        for (uint32_t i = old; i < length; ++i)
            array->elements.data[i] = kJsHole;
    }
    // The indexed properties at or past the length go, and those below keep their order. A length that grows has none
    // past it.
    JsPropertyStore* store = length < array->length ? array->store : nullptr;
    if (store != nullptr) {
        uint32_t kept = 0;
        for (uint32_t i = 0; i < store->indexed.count; ++i) {
            if (store->indexed.data[i].index < length)
                store->indexed.data[kept++] = store->indexed.data[i];
        }
        if (kept != store->indexed.count) {
            store->indexed.count = kept;
            if (store->indexedIndex != nullptr)
                buildIndexedIndex(store);
        }
    }
    array->length = length;
}

bool jsArrayShrink(JsObject* object, uint32_t length) {
    // A length that grows deletes nothing.
    if (length >= jsAs<JsArrayObject>(object)->length) {
        jsArraySetLength(object, length);
        return true;
    }
    // Dense elements are configurable, so only an indexed property can stop the deletions: the highest that cannot be
    // deleted stays, with those below it.
    uint32_t kept = length;
    const RawArray<JsIndexedEntry>& indexed = indexedOf(object);
    for (uint32_t i = 0; i < indexed.count; ++i) {
        const JsIndexedEntry& entry = indexed.data[i];
        if (entry.index >= kept && (entry.flags & JsPropertyFlag_Configurable) == 0)
            kept = entry.index + 1;
    }
    jsArraySetLength(object, kept);
    return kept == length;
}

void jsArrayPush(JsObject* object, PrJsValue value) {
    jsWriteBarrier(object);
    JsArrayObject* array = jsAs<JsArrayObject>(object);
    if (array->elements.count == array->length) {
        array->elements.push(value);
        ++array->length;
        return;
    }
    jsArraySetLength(array, array->length + 1);
    if (array->length - 1 < array->elements.count)
        array->elements.data[array->length - 1] = value;
}

bool jsHoldsNoIndices(const JsObject* PR_NULLABLE proto) {
    for (const JsObject* o = proto; o != nullptr; o = o->proto) {
        if ((o->objectClass != JsObjectClass_Plain && o->objectClass != JsObjectClass_Array) || indexedOf(o).count != 0 ||
                (o->objectClass == JsObjectClass_Array && jsAs<JsArrayObject>(o)->elements.count != 0))
            return false;
    }
    return true;
}

bool jsArrayWriteElement(JsObject* object, uint32_t index, PrJsValue value) {
    if (object->objectClass != JsObjectClass_Array)
        return false;
    JsArrayObject* array = jsAs<JsArrayObject>(object);
    bool dense = index < array->elements.count;
    if (dense && !jsIsHole(array->elements.data[index])) {
        jsWriteBarrier(array);
        array->elements.data[index] = value;
        return true;
    }
    // A new element: in a hole, or at the end of the dense elements, below the length or at it where the length may
    // grow.
    bool end = index == array->elements.count && (index < array->length || (index == array->length &&
        !array->lengthReadOnly && index != 4294967294u));
    if ((!dense && !end) || !array->extensible || indexedOf(array).count != 0 || !jsHoldsNoIndices(array->proto))
        return false;
    jsWriteBarrier(array);
    if (dense) {
        array->elements.data[index] = value;
    } else {
        array->elements.push(value);
        if (index == array->length)
            ++array->length;
    }
    return true;
}

bool jsArrayElementsAreStorage(const JsObject* object) {
    if (object->objectClass != JsObjectClass_Array)
        return false;
    const JsArrayObject* array = jsAs<JsArrayObject>(object);
    return array->extensible && !array->lengthReadOnly && indexedOf(array).count == 0 &&
        array->elements.count == array->length && jsHoldsNoIndices(array->proto);
}

void jsOwnKeys(JsHeap* heap, JsObject* object, JsKeyFilter filter, RawArray<JsKey>* out) {
    bool enumerableOnly = (filter & JsKeyFilter_Enumerable) != 0;
    if ((filter & JsKeyFilter_Strings) != 0)
        ownIndices(object, enumerableOnly, out);
    // The names in the order they were added: the strings, then the symbols.
    if ((filter & JsKeyFilter_Strings) != 0)
        ownNames(heap, object, enumerableOnly, false, out);
    if ((filter & JsKeyFilter_Symbols) != 0)
        ownNames(heap, object, enumerableOnly, true, out);
}

} // namespace pr_impl
