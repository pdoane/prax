// Map and Set. A collection's entries are cells (JsEntry) in a list in the order they were added, which its index
// (JsCollectionIndex) holds with a table that finds an entry by its key's hash. A deleted entry leaves the list and the
// table at once, and keeps its next, so that an iterator that is running sees what is added after it started and skips
// what is deleted. `length` counts the live entries. A collection's iterator holds its next entry in `entry`, until it
// is done, and its kind in `magic`.
//
// The table compares only the keys whose hashes match. Keys that SameValueZero (ecma262/#sec-samevaluezero) equates
// hash alike: a number by its bits, as -0 is +0 and every NaN is the one; a string by its text; a symbol by its id; and
// an object by the identity hash that it is given when it first becomes a key, which stays with it wherever it lives.
//
// ecma262 - https://tc39.es/ecma262/#sec-keyed-collections

#include "js/src/js_collection.h"

#include "pr/alloc.h"

#include "js/src/js_bigint.h"
#include "js/src/js_interp.h"
#include "js/src/js_iterator.h"
#include "js/src/js_object.h"
#include "js/src/js_symbol.h"
#include "js/src/js_weak_ref.h"

namespace pr_impl {

namespace {

bool result(JsCallInfo* call, PrJsValue value) {
    call->result = value;
    return true;
}

bool thisCollection(JsCallInfo* call, JsObjectClass objectClass, JsInternalObject** out) {
    JsObject* object = jsObjectOf(call->receiver);
    *out = object != nullptr && object->objectClass == objectClass ? jsAs<JsInternalObject>(object) : nullptr;
    if (*out == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError,
            objectClass == JsObjectClass_Map ? "the receiver is not a Map" : "the receiver is not a Set");
    return true;
}

// A key of -0 is +0.
PrJsValue normalized(PrJsValue key) {
    return jsIsNumber(key) && jsNumberOf(key) == 0 ? jsNumber(0) : key;
}

// The hash of a normalized key, which the key's object is given if it has none and `give` is set. Returns false for an
// object without one, which is no key of any collection.
bool keyHash(PrJsValue key, bool give, uint32_t* out) {
    if (const JsString* string = jsStringOf(key)) {
        // A rope's hash waits on its text.
        jsStringBytes(string);
        *out = string->hash;
        return true;
    }
    if (const JsObject* object = jsObjectOf(key)) {
        if (object->identityHash == 0) {
            if (!give)
                return false;
            uint64_t bits = uintptr_t(object);
            bits = (bits ^ (bits >> 33)) * 0xff51afd7ed558ccdull;
            object->identityHash = uint32_t(bits >> 32) | 1;
        }
        *out = object->identityHash;
        return true;
    }
    if (const JsSymbol* symbol = jsSymbolOf(key)) {
        *out = symbol->id;
        return true;
    }
    // A BigInt cell is equal to any other of the same digits.
    if (jsBigIntOf(key) != nullptr) {
        *out = jsBigIntHash(key);
        return true;
    }
    *out = uint32_t(key.bits ^ (key.bits >> 32));
    return true;
}

// The table's slot where the search for a hash starts.
uint32_t home(uint32_t hash, uint32_t mask) {
    uint32_t mixed = hash * 0x9e3779b9u;
    return (mixed ^ (mixed >> 16)) & mask;
}

// The live entry of a normalized key with `hash`, or null.
JsEntry* findHashed(const JsInternalObject* collection, PrJsValue key, uint32_t hash) {
    const JsCollectionIndex* index = collection->collectionIndex;
    if (index == nullptr || index->slots == nullptr)
        return nullptr;
    for (uint32_t i = home(hash, index->mask);; i = (i + 1) & index->mask) {
        JsEntry* entry = index->slots[i];
        if (entry == nullptr)
            return nullptr;
        if (entry->hash == hash && jsSameValueZero(entry->key, key))
            return entry;
    }
}

// Puts a live entry in the first free slot from its hash's. An entry is in the table once: a copy would outlive its
// deletion, and find the cell after the collector reuses it.
void place(JsCollectionIndex* index, JsEntry* entry) {
    uint32_t i = home(entry->hash, index->mask);
    while (index->slots[i] != nullptr) {
        PR_ASSERT(index->slots[i] != entry);
        i = (i + 1) & index->mask;
    }
    index->slots[i] = entry;
}

// Gives the table room for `count` live entries, at most half of its slots, by doubling it and placing every live entry
// again.
void reserve(JsCollectionIndex* index, uint32_t count) {
    uint32_t slots = index->slots == nullptr ? 0 : index->mask + 1;
    if (count <= slots / 2)
        return;
    uint32_t grown = slots == 0 ? 8 : slots * 2;
    prMemoryFree(index->slots);
    index->slots = allocZeroedArray<JsEntry*>(grown);
    index->mask = grown - 1;
    for (JsEntry* entry = jsEntryLive(index->first); entry != nullptr; entry = jsEntryLive(entry->next))
        place(index, entry);
}

// Takes a live entry out of the table, and moves back each entry after it in its run whose hash's slot allows, so that
// no search stops early at the slot it leaves.
void unplace(JsCollectionIndex* index, const JsEntry* entry) {
    uint32_t mask = index->mask;
    uint32_t hole = home(entry->hash, mask);
    while (index->slots[hole] != entry)
        hole = (hole + 1) & mask;
    index->slots[hole] = nullptr;
    for (uint32_t i = (hole + 1) & mask; index->slots[i] != nullptr; i = (i + 1) & mask) {
        // An entry may fill the hole unless its hash's slot lies after the hole, up to the entry, cyclically.
        uint32_t from = home(index->slots[i]->hash, mask);
        if (((i - from) & mask) >= ((i - hole) & mask)) {
            index->slots[hole] = index->slots[i];
            index->slots[i] = nullptr;
            hole = i;
        }
    }
}

// An entry whose key is the hole: a sentinel, until an entry that is added fills it.
JsEntry* entryCreate(JsHeap* heap) {
    JsEntry* entry = static_cast<JsEntry*>(jsAllocate(heap, JsCellKind_Entry, sizeof(JsEntry)));
    entry->key = kJsHole;
    entry->value = kJsUndefined;
    return entry;
}

// A collection's index, which an empty list starts.
JsCollectionIndex* indexOf(JsInternalObject* collection) {
    JsCollectionIndex*& index = collection->collectionIndex;
    if (index == nullptr) {
        jsWriteBarrier(collection);
        JsEntry* sentinel = entryCreate(jsCellHeap(collection));
        index = allocZeroed<JsCollectionIndex>();
        index->first = sentinel;
        index->sentinel = sentinel;
    }
    return index;
}

// The entries of an iterable for Map (ecma262/#sec-map-iterable), and its values for Set (ecma262/#sec-set-iterable):
// each through the collection's own set or add, which may be replaced.
bool addFromIterable(JsCallInfo* call, JsInternalObject* collection, PrJsValue iterable) {
    JsRealm* realm = call->realm;
    bool isMap = collection->objectClass == JsObjectClass_Map || collection->objectClass == JsObjectClass_WeakMap;
    PrJsValue adder = kJsUndefined;
    if (!jsGetNamed(realm, jsCellValue(collection), isMap ? "set" : "add", &adder))
        return false;
    JsObject* function = jsObjectOf(adder);
    if (function == nullptr || !jsIsCallable(function))
        return jsThrow(realm, PrJsErrorKind_TypeError, isMap ? "the Map's set is not a function" :
            "the Set's add is not a function");
    JsIteratorRecord record = {};
    if (!jsGetIterator(realm, iterable, &record))
        return false;
    // Each step's values are the collection's once it adds them, which the scope then keeps no longer.
    uint32_t mark = realm->heap->scope.count;
    for (;; jsScopeRestore(realm->heap, mark)) {
        PrJsValue item = kJsUndefined;
        bool done = false;
        if (!jsIteratorStep(realm, record, &item, &done))
            return false;
        if (done)
            return true;
        PrJsValue args[2] = {item, kJsUndefined};
        bool ok = true;
        if (isMap) {
            if (jsObjectOf(item) == nullptr) {
                ok = jsThrow(realm, PrJsErrorKind_TypeError, "a Map's entry is not an object");
            } else {
                ok = jsGet(realm, item, jsKeyIndex(0), &args[0]) && jsGet(realm, item, jsKeyIndex(1), &args[1]);
            }
        }
        PrJsValue ignored = kJsUndefined;
        if (ok)
            ok = jsCall(realm, adder, jsCellValue(collection), args, isMap ? 2 : 1, &ignored);
        if (!ok) {
            jsIteratorCloseQuietly(realm, record.iterator);
            return false;
        }
    }
}

// Map (ecma262/#sec-map-iterable) and Set (ecma262/#sec-set-iterable), by the magic: the JsObjectClass.
bool collectionConstruct(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsObjectClass objectClass = JsObjectClass(call->callee->magic);
    bool isMap = objectClass == JsObjectClass_Map;
    if (!call->construct)
        return jsThrow(realm, PrJsErrorKind_TypeError, isMap ? "Map is called without new" : "Set is called without new");
    JsObject* proto = nullptr;
    auto intrinsic = [isMap](const JsRealm* r) { return isMap ? r->mapPrototype : r->setPrototype; };
    if (!jsPrototypeFromConstructor(realm, call->newTarget, intrinsic, &proto))
        return false;
    JsInternalObject* collection = jsObjectCreateAs<JsInternalObject>(call->heap, proto, objectClass);
    call->result = jsCellValue(collection);
    PrJsValue iterable = jsArg(call, 0);
    return jsIsNullish(iterable) || addFromIterable(call, collection, iterable);
}

// Map.prototype's get (ecma262/#sec-map.prototype.get), set (ecma262/#sec-map.prototype.set), has
// (ecma262/#sec-map.prototype.has) and delete (ecma262/#sec-map.prototype.delete), by the magic: 0 to 3.
bool mapAccess(JsCallInfo* call) {
    JsInternalObject* map = nullptr;
    if (!thisCollection(call, JsObjectClass_Map, &map))
        return false;
    PrJsValue key = jsArg(call, 0);
    switch (call->callee->magic) {
        case 0: {
            const JsEntry* entry = jsCollectionFind(map, key);
            return result(call, entry == nullptr ? kJsUndefined : entry->value);
        }
        case 1:
            jsCollectionSet(map, key, jsArg(call, 1));
            return result(call, call->receiver);
        case 2:
            return result(call, jsBool(jsCollectionFind(map, key) != nullptr));
        default:
            return result(call, jsBool(jsCollectionDelete(map, key)));
    }
}

// Set.prototype's add (ecma262/#sec-set.prototype.add), has (ecma262/#sec-set.prototype.has) and delete
// (ecma262/#sec-set.prototype.delete), by the magic: 0 to 2.
bool setAccess(JsCallInfo* call) {
    JsInternalObject* set = nullptr;
    if (!thisCollection(call, JsObjectClass_Set, &set))
        return false;
    PrJsValue value = jsArg(call, 0);
    switch (call->callee->magic) {
        case 0:
            jsCollectionSet(set, value, kJsUndefined);
            return result(call, call->receiver);
        case 1:
            return result(call, jsBool(jsCollectionFind(set, value) != nullptr));
        default:
            return result(call, jsBool(jsCollectionDelete(set, value)));
    }
}

// get Map.prototype.size (ecma262/#sec-get-map.prototype.size) and get Set.prototype.size
// (ecma262/#sec-get-set.prototype.size), by the magic: the collection's JsObjectClass.
bool collectionSize(JsCallInfo* call) {
    JsInternalObject* collection = nullptr;
    if (!thisCollection(call, JsObjectClass(call->callee->magic), &collection))
        return false;
    return result(call, jsNumber(collection->length));
}

// Map.prototype.clear (ecma262/#sec-map.prototype.clear) and Set.prototype.clear (ecma262/#sec-set.prototype.clear).
bool collectionClear(JsCallInfo* call) {
    JsInternalObject* collection = nullptr;
    if (!thisCollection(call, JsObjectClass(call->callee->magic), &collection))
        return false;
    jsCollectionClear(collection);
    return result(call, kJsUndefined);
}

// Map.prototype.forEach (ecma262/#sec-map.prototype.foreach) and Set.prototype.forEach
// (ecma262/#sec-set.prototype.foreach).
bool collectionForEach(JsCallInfo* call) {
    JsInternalObject* collection = nullptr;
    if (!thisCollection(call, JsObjectClass(call->callee->magic), &collection))
        return false;
    return jsCollectionForEach(call->realm, collection, jsArg(call, 0), jsArg(call, 1), call->receiver) &&
        result(call, kJsUndefined);
}

// %MapIteratorPrototype%.next (ecma262/#sec-%mapiteratorprototype%.next) and %SetIteratorPrototype%.next
// (ecma262/#sec-%setiteratorprototype%.next), by the magic: the iterator's JsObjectClass.
bool collectionIteratorNext(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsObject* receiver = jsObjectOf(call->receiver);
    JsObjectClass objectClass = JsObjectClass(call->callee->magic);
    if (receiver == nullptr || receiver->objectClass != objectClass)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the receiver is not the collection's iterator");
    JsInternalObject* iterator = jsAs<JsInternalObject>(receiver);
    // An iterator that reaches the end is done, and stays done after entries are added.
    const JsEntry* entry = jsEntryLive(iterator->entry);
    jsWriteBarrier(iterator);
    iterator->entry = entry == nullptr ? nullptr : entry->next;
    if (entry == nullptr)
        return result(call, jsCellValue(jsIterResult(realm, kJsUndefined, true)));
    PrJsValue key = entry->key;
    PrJsValue value = objectClass == JsObjectClass_MapIterator ? entry->value : key;
    if (iterator->magic == PrJsIterationKind_Keys)
        return result(call, jsCellValue(jsIterResult(realm, key, false)));
    if (iterator->magic == PrJsIterationKind_Values)
        return result(call, jsCellValue(jsIterResult(realm, value, false)));
    JsArrayObject* pair = jsArrayCreate(call->heap, realm, 0);
    jsArrayPush(pair, key);
    jsArrayPush(pair, value);
    return result(call, jsCellValue(jsIterResult(realm, jsCellValue(pair), false)));
}

// The methods that make an iterator, as Map.prototype.keys (ecma262/#sec-map.prototype.keys) and Set.prototype.values
// (ecma262/#sec-set.prototype.values) do, by the magic: the collection's JsObjectClass and the PrJsIterationKind above
// 8.
bool collectionIterator(JsCallInfo* call) {
    JsObjectClass objectClass = JsObjectClass(call->callee->magic & 0xff);
    JsInternalObject* collection = nullptr;
    if (!thisCollection(call, objectClass, &collection))
        return false;
    PrJsIterationKind kind = PrJsIterationKind(call->callee->magic >> 8);
    return result(call, jsCellValue(jsCollectionIterator(call->realm, collection, kind)));
}

// Appends a value to the array of its key in a Map, -0 as +0, which an empty array starts.
bool addToMapGroup(void* PR_NULLABLE context, PrJsValue value, PrJsValue key) {
    JsCallInfo* call = static_cast<JsCallInfo*>(context);
    JsInternalObject* groups = jsAs<JsInternalObject>(jsObjectOf(call->result));
    const JsEntry* entry = jsCollectionFind(groups, normalized(key));
    JsObject* group = nullptr;
    if (entry != nullptr) {
        group = jsObjectOf(entry->value);
    } else {
        group = jsArrayCreate(call->heap, call->realm, 0);
        jsCollectionSet(groups, key, jsCellValue(group));
    }
    jsArrayPush(group, value);
    return true;
}

// Map.groupBy(items, callback) (ecma262/#sec-map.groupby): a Map from each key to an array of its group, in the order
// the keys came.
bool mapGroupBy(JsCallInfo* call) {
    PrJsValue callback = jsArg(call, 1);
    JsObject* function = jsObjectOf(callback);
    if (function == nullptr || !jsIsCallable(function))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "groupBy takes a function");
    call->result = jsCellValue(jsCollectionCreate(call->realm, true));
    return jsGroupBy(call->realm, jsArg(call, 0), callback, addToMapGroup, call);
}

// Map.prototype.getOrInsert (tc39/proposal-upsert/#sec-map.prototype.getorinsert) and getOrInsertComputed
// (tc39/proposal-upsert/#sec-map.prototype.getorinsertcomputed), by the magic: 1 for the computed one, whose callback
// may change the map before its value is set.
bool mapGetOrInsert(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* map = nullptr;
    if (!thisCollection(call, JsObjectClass_Map, &map))
        return false;
    bool computed = call->callee->magic == 1;
    PrJsValue callback = jsArg(call, 1);
    if (computed && (jsObjectOf(callback) == nullptr || !jsIsCallable(jsObjectOf(callback))))
        return jsThrow(realm, PrJsErrorKind_TypeError, "getOrInsertComputed takes a function");
    PrJsValue key = normalized(jsArg(call, 0));
    if (const JsEntry* entry = jsCollectionFind(map, key))
        return result(call, entry->value);
    PrJsValue value = jsArg(call, 1);
    if (computed && !jsCall(realm, callback, kJsUndefined, &key, 1, &value))
        return false;
    jsCollectionSet(map, key, value);
    return result(call, value);
}

// WeakMap.prototype.getOrInsert (tc39/proposal-upsert/#sec-weakmap.prototype.getorinsert) and getOrInsertComputed
// (tc39/proposal-upsert/#sec-weakmap.prototype.getorinsertcomputed), by the magic: 1 for the computed one.
bool weakMapGetOrInsert(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsWeak* weak = jsWeakOf(call->receiver, JsObjectClass_WeakMap);
    if (weak == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the receiver is not a WeakMap");
    bool computed = call->callee->magic == 1;
    PrJsValue callback = jsArg(call, 1);
    if (computed && (jsObjectOf(callback) == nullptr || !jsIsCallable(jsObjectOf(callback))))
        return jsThrow(realm, PrJsErrorKind_TypeError, "getOrInsertComputed takes a function");
    JsCell* key = jsWeakCellOf(jsArg(call, 0));
    if (key == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the value cannot be held weakly");
    uint32_t entry = jsWeakFind(weak, key);
    if (entry != kJsNone)
        return result(call, weak->entries.data[entry].value);
    PrJsValue value = jsArg(call, 1);
    PrJsValue keyValue = jsArg(call, 0);
    if (computed && !jsCall(realm, callback, kJsUndefined, &keyValue, 1, &value))
        return false;
    // The callback may have added the key.
    entry = jsWeakFind(weak, key);
    if (entry == kJsNone) {
        jsWeakAdd(weak, key, value, nullptr);
    } else {
        jsWriteBarrier(weak);
        weak->entries.data[entry].value = value;
    }
    return result(call, value);
}

// ---------------------------------------------------------------------------------------------------------------------
// Set methods (ecma262/#sec-set.prototype.union and the methods after it)

// A set-like object's record (ecma262/#sec-getsetrecord): the object, its size, and its has and keys.
struct SetRecord {
    PrJsValue object;
    double size;
    PrJsValue has;
    PrJsValue keys;
};

// GetSetRecord (ecma262/#sec-getsetrecord).
bool setRecordOf(JsRealm* realm, PrJsValue value, SetRecord* out) {
    JsHeap* heap = realm->heap;
    if (jsObjectOf(value) == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the argument is not an object");
    out->object = value;
    PrJsValue rawSize = kJsUndefined;
    double size = 0;
    if (!jsGet(realm, value, jsKeyName(jsNameFromText(heap, "size")), &rawSize) || !jsToNumber(realm, rawSize, &size))
        return false;
    if (size != size)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the argument's size is not a number");
    out->size = jsToIntegerOrInfinity(size);
    if (out->size < 0)
        return jsThrow(realm, PrJsErrorKind_RangeError, "the argument's size is negative");
    if (!jsGet(realm, value, jsKeyName(jsNameFromText(heap, "has")), &out->has))
        return false;
    if (jsObjectOf(out->has) == nullptr || !jsIsCallable(jsObjectOf(out->has)))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the argument's has is not a function");
    if (!jsGet(realm, value, jsKeyName(jsNameFromText(heap, "keys")), &out->keys))
        return false;
    if (jsObjectOf(out->keys) == nullptr || !jsIsCallable(jsObjectOf(out->keys)))
        return jsThrow(realm, PrJsErrorKind_TypeError, "the argument's keys is not a function");
    return true;
}

// Whether the set-like object has `value`, as its has answers.
bool otherHas(JsRealm* realm, const SetRecord& other, PrJsValue value, bool* out) {
    PrJsValue answer = kJsUndefined;
    if (!jsCall(realm, other.has, other.object, &value, 1, &answer))
        return false;
    *out = jsToBoolean(answer);
    return true;
}

// Calls `visit` with each value of the set as forEach reaches it, which may change the set: an entry that is added is
// visited, and one that is deleted before it is reached is not. `visit` returns false after throwing, and sets `stop`
// to end the walk.
template <typename Visit>
bool eachValue(JsRealm* realm, JsInternalObject* set, Visit visit) {
    // The entry that is reached stays alive while `visit` runs, which may delete it, so that its next leads on.
    JsHeap* heap = realm->heap;
    uint32_t kept = heap->scope.count;
    for (JsEntry* entry = jsCollectionFirst(set); entry != nullptr; entry = jsEntryLive(entry->next)) {
        jsScopeRestore(heap, kept);
        heap->scope.push(entry);
        bool stop = false;
        if (!visit(entry->key, &stop))
            return false;
        if (stop)
            break;
    }
    return true;
}

// Calls `visit` with each value that the set-like object's keys gives, normalized as a key is, until it returns false
// after throwing, or sets `stop`, which closes the iterator. `begin` runs once keys() gave the iterator, before the
// first step, as the steps that copy the receiver after they call keys() do.
template <typename Begin, typename Visit>
bool eachKey(JsRealm* realm, const SetRecord& other, Begin begin, Visit visit) {
    JsIteratorRecord keys = {};
    if (!jsGetIteratorFromMethod(realm, other.object, other.keys, &keys))
        return false;
    begin();
    // A step keeps nothing that the visit does not keep itself.
    uint32_t mark = realm->heap->scope.count;
    for (;; jsScopeRestore(realm->heap, mark)) {
        PrJsValue value = kJsUndefined;
        bool done = false;
        if (!jsIteratorStep(realm, keys, &value, &done))
            return false;
        if (done)
            return true;
        bool stop = false;
        if (!visit(normalized(value), &stop))
            return false;
        if (stop)
            return jsIteratorClose(realm, keys.iterator);
    }
}

template <typename Visit>
bool eachKey(JsRealm* realm, const SetRecord& other, Visit visit) {
    return eachKey(realm, other, [] {}, visit);
}

// A new Set of the realm with the values of `set`.
JsInternalObject* setCopy(JsRealm* realm, JsInternalObject* set) {
    JsInternalObject* copy = jsCollectionCreate(realm, false);
    for (JsEntry* entry = jsCollectionFirst(set); entry != nullptr; entry = jsEntryLive(entry->next))
        jsCollectionSet(copy, entry->key, kJsUndefined);
    return copy;
}

// The operations of Set.prototype that take a set-like object, in the magic.
enum {
    SetOperation_Union,
    SetOperation_Intersection,
    SetOperation_Difference,
    SetOperation_SymmetricDifference,
    SetOperation_IsSubsetOf,
    SetOperation_IsSupersetOf,
    SetOperation_IsDisjointFrom,
};
typedef uint32_t SetOperation;

// union (ecma262/#sec-set.prototype.union), intersection (ecma262/#sec-set.prototype.intersection), difference
// (ecma262/#sec-set.prototype.difference), symmetricDifference (ecma262/#sec-set.prototype.symmetricdifference),
// isSubsetOf (ecma262/#sec-set.prototype.issubsetof), isSupersetOf (ecma262/#sec-set.prototype.issupersetof) and
// isDisjointFrom (ecma262/#sec-set.prototype.isdisjointfrom), by the magic: the SetOperation. Each reads whichever of
// the two is smaller, the receiver by the other's has, or the other by its keys.
bool setOperation(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* set = nullptr;
    SetRecord other = {};
    if (!thisCollection(call, JsObjectClass_Set, &set) || !setRecordOf(realm, jsArg(call, 0), &other))
        return false;
    double size = set->length;
    switch (SetOperation(call->callee->magic)) {
        case SetOperation_Union: {
            // The copy follows the call of the other's keys() (ecma262/#sec-set.prototype.union).
            JsInternalObject* out = nullptr;
            auto copy = [&] {
                out = setCopy(realm, set);
                call->result = jsCellValue(out);
            };
            return eachKey(realm, other, copy, [&](PrJsValue value, bool*) {
                jsCollectionSet(out, value, kJsUndefined);
                return true;
            });
        }
        case SetOperation_Intersection: {
            JsInternalObject* out = jsCollectionCreate(realm, false);
            call->result = jsCellValue(out);
            if (size <= other.size) {
                return eachValue(realm, set, [&](PrJsValue value, bool*) {
                    bool in = false;
                    if (!otherHas(realm, other, value, &in))
                        return false;
                    if (in)
                        jsCollectionSet(out, value, kJsUndefined);
                    return true;
                });
            }
            return eachKey(realm, other, [&](PrJsValue value, bool*) {
                if (jsCollectionFind(set, value) != nullptr)
                    jsCollectionSet(out, value, kJsUndefined);
                return true;
            });
        }
        case SetOperation_Difference: {
            JsInternalObject* out = setCopy(realm, set);
            call->result = jsCellValue(out);
            if (size <= other.size) {
                return eachValue(realm, out, [&](PrJsValue value, bool*) {
                    bool in = false;
                    if (!otherHas(realm, other, value, &in))
                        return false;
                    if (in)
                        jsCollectionDelete(out, value);
                    return true;
                });
            }
            return eachKey(realm, other, [&](PrJsValue value, bool*) {
                jsCollectionDelete(out, value);
                return true;
            });
        }
        case SetOperation_SymmetricDifference: {
            // The copy follows the call of the other's keys() (ecma262/#sec-set.prototype.symmetricdifference).
            JsInternalObject* out = nullptr;
            auto copy = [&] {
                out = setCopy(realm, set);
                call->result = jsCellValue(out);
            };
            return eachKey(realm, other, copy, [&](PrJsValue value, bool*) {
                if (jsCollectionFind(set, value) != nullptr)
                    jsCollectionDelete(out, value);
                else
                    jsCollectionSet(out, value, kJsUndefined);
                return true;
            });
        }
        case SetOperation_IsSubsetOf: {
            call->result = jsBool(size <= other.size);
            if (size > other.size)
                return true;
            return eachValue(realm, set, [&](PrJsValue value, bool* stop) {
                bool in = false;
                if (!otherHas(realm, other, value, &in))
                    return false;
                *stop = !in;
                call->result = jsBool(in);
                return true;
            });
        }
        case SetOperation_IsSupersetOf: {
            call->result = jsBool(size >= other.size);
            if (size < other.size)
                return true;
            return eachKey(realm, other, [&](PrJsValue value, bool* stop) {
                *stop = jsCollectionFind(set, value) == nullptr;
                call->result = jsBool(!*stop);
                return true;
            });
        }
        default: {
            call->result = jsBool(true);
            if (size <= other.size) {
                return eachValue(realm, set, [&](PrJsValue value, bool* stop) {
                    bool in = false;
                    if (!otherHas(realm, other, value, &in))
                        return false;
                    *stop = in;
                    call->result = jsBool(!in);
                    return true;
                });
            }
            return eachKey(realm, other, [&](PrJsValue value, bool* stop) {
                *stop = jsCollectionFind(set, value) != nullptr;
                call->result = jsBool(!*stop);
                return true;
            });
        }
    }
}

// WeakMap (ecma262/#sec-weakmap-iterable) and WeakSet (ecma262/#sec-weakset-iterable), by the magic: the JsObjectClass.
bool weakConstruct(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsObjectClass objectClass = JsObjectClass(call->callee->magic);
    bool isMap = objectClass == JsObjectClass_WeakMap;
    if (!call->construct)
        return jsThrow(realm, PrJsErrorKind_TypeError, isMap ? "WeakMap is called without new" :
            "WeakSet is called without new");
    JsObject* proto = nullptr;
    auto intrinsic = [isMap](const JsRealm* r) { return isMap ? r->weakMapPrototype : r->weakSetPrototype; };
    if (!jsPrototypeFromConstructor(realm, call->newTarget, intrinsic, &proto))
        return false;
    JsInternalObject* collection = jsObjectCreateAs<JsInternalObject>(call->heap, proto, objectClass);
    jsWeakCreate(call->heap, collection, isMap ? JsWeakKind_Map : JsWeakKind_Set);
    call->result = jsCellValue(collection);
    PrJsValue iterable = jsArg(call, 0);
    return jsIsNullish(iterable) || addFromIterable(call, collection, iterable);
}

// WeakMap.prototype's (ecma262/#sec-weakmap.prototype) get, set, has and delete, and WeakSet.prototype's
// (ecma262/#sec-weakset.prototype) add, has and delete, by the magic: the JsObjectClass, and the method in the bits
// above 8, 0 to 3 for a map's and 4 to 6 for a set's.
bool weakAccess(JsCallInfo* call) {
    JsObjectClass objectClass = JsObjectClass(call->callee->magic & 0xff);
    uint32_t method = call->callee->magic >> 8;
    JsWeak* weak = jsWeakOf(call->receiver, objectClass);
    if (weak == nullptr && objectClass == JsObjectClass_WeakMap)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not a WeakMap");
    if (weak == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not a WeakSet");
    JsCell* key = jsWeakCellOf(jsArg(call, 0));
    bool adds = method == 1 || method == 4;
    if (key == nullptr) {
        if (adds)
            return jsThrow(call->realm, PrJsErrorKind_TypeError, "the value cannot be held weakly");
        return result(call, method == 0 ? kJsUndefined : jsBool(false));
    }
    uint32_t entry = jsWeakFind(weak, key);
    switch (method) {
        case 0:
            return result(call, entry == kJsNone ? kJsUndefined : weak->entries.data[entry].value);
        case 1:
        case 4:
            if (entry == kJsNone)
                jsWeakAdd(weak, key, method == 1 ? jsArg(call, 1) : kJsUndefined, nullptr);
            else {
                jsWriteBarrier(weak);
                weak->entries.data[entry].value = jsArg(call, 1);
            }
            return result(call, call->receiver);
        case 2:
        case 5:
            return result(call, jsBool(entry != kJsNone));
        default:
            if (entry != kJsNone)
                jsWeakRemove(weak, entry);
            return result(call, jsBool(entry != kJsNone));
    }
}

JsObject* defineWeak(JsRealm* realm, PrStringView name, JsObjectClass objectClass) {
    JsHeap* heap = realm->heap;
    JsObject* prototype = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    JsNativeObject* constructor = jsNativeCreate(realm, name, 0, weakConstruct, objectClass);
    constructor->isConstructor = true;
    jsDefineOwn(heap, constructor, jsKeyName(heap->namePrototype), jsCellValue(prototype), 0);
    jsDefineOwn(heap, prototype, jsKeyName(heap->nameConstructor), jsCellValue(constructor), JsPropertyFlag_Hidden);
    jsDefineNamed(realm, realm->global, name, jsCellValue(constructor), JsPropertyFlag_Hidden);
    jsDefineOwn(heap, prototype, jsWellKnownKey(heap, JsWellKnown_ToStringTag), jsCellValue(jsStringFromText(heap, name)),
        JsPropertyFlag_Configurable);
    return prototype;
}

bool speciesGetter(JsCallInfo* call) {
    return result(call, call->receiver);
}

JsNativeObject* method(JsRealm* realm, JsObject* target, PrStringView name, uint32_t length, JsNativeFn fn,
        uint32_t magic = 0) {
    JsNativeObject* function = jsNativeCreate(realm, name, length, fn, magic);
    jsDefineNamed(realm, target, name, jsCellValue(function), JsPropertyFlag_Hidden);
    return function;
}

void getter(JsRealm* realm, JsObject* target, JsKey key, PrStringView name, JsNativeFn fn, uint32_t magic) {
    JsHeap* heap = realm->heap;
    JsAccessor* accessor = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
    accessor->getter = jsCellValue(jsNativeCreate(realm, name, 0, fn, magic));
    jsDefineOwn(heap, target, key, jsCellValue(accessor), JsPropertyFlag_Configurable | JsPropertyFlag_Accessor);
}

// Defines a collection's constructor, prototype and iterator prototype, and the methods that the two share.
JsObject* defineCollection(JsRealm* realm, PrStringView name, JsObjectClass objectClass,
        JsObjectClass iteratorClass, JsObject** iteratorPrototype) {
    JsHeap* heap = realm->heap;
    JsObject* prototype = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    JsNativeObject* constructor = jsNativeCreate(realm, name, 0, collectionConstruct, objectClass);
    constructor->isConstructor = true;
    jsDefineOwn(heap, constructor, jsKeyName(heap->namePrototype), jsCellValue(prototype), 0);
    jsDefineOwn(heap, prototype, jsKeyName(heap->nameConstructor), jsCellValue(constructor), JsPropertyFlag_Hidden);
    jsDefineNamed(realm, realm->global, name, jsCellValue(constructor), JsPropertyFlag_Hidden);
    getter(realm, constructor, jsWellKnownKey(heap, JsWellKnown_Species), "get [Symbol.species]", speciesGetter, 0);
    getter(realm, prototype, jsKeyName(jsNameFromText(heap, "size")), "get size", collectionSize, objectClass);
    method(realm, prototype, "clear", 0, collectionClear, objectClass);
    method(realm, prototype, "forEach", 1, collectionForEach, objectClass);
    jsDefineOwn(heap, prototype, jsWellKnownKey(heap, JsWellKnown_ToStringTag), jsCellValue(jsStringFromText(heap, name)),
        JsPropertyFlag_Configurable);
    *iteratorPrototype = jsObjectCreate(heap, realm->iteratorPrototype, JsObjectClass_Plain);
    method(realm, *iteratorPrototype, "next", 0, collectionIteratorNext, iteratorClass);
    PrRawString tag = prRawStringCopy(name);
    prRawStringAppend(&tag, " Iterator");
    jsDefineOwn(heap, *iteratorPrototype, jsWellKnownKey(heap, JsWellKnown_ToStringTag),
        jsCellValue(jsStringFromText(heap, prRawStringView(&tag))), JsPropertyFlag_Configurable);
    prRawStringReset(&tag);
    return prototype;
}

} // namespace

JsInternalObject* jsCollectionCreate(JsRealm* realm, bool map) {
    return jsObjectCreateAs<JsInternalObject>(realm->heap, map ? realm->mapPrototype : realm->setPrototype,
        map ? JsObjectClass_Map : JsObjectClass_Set);
}

JsEntry* jsCollectionFind(const JsInternalObject* collection, PrJsValue key) {
    key = normalized(key);
    uint32_t hash = 0;
    if (!keyHash(key, false, &hash))
        return nullptr;
    return findHashed(collection, key, hash);
}

JsEntry* jsCollectionFirst(const JsInternalObject* collection) {
    const JsCollectionIndex* index = collection->collectionIndex;
    return index == nullptr ? nullptr : jsEntryLive(index->first);
}

JsEntry* jsEntryLive(JsEntry* entry) {
    for (; entry != nullptr && entry->next != nullptr; entry = entry->next) {
        if (!jsIsHole(entry->key))
            return entry;
    }
    return nullptr;
}

// A new entry fills the sentinel, and a new sentinel ends the list after it.
void jsCollectionSet(JsInternalObject* collection, PrJsValue key, PrJsValue value) {
    key = normalized(key);
    uint32_t hash = 0;
    keyHash(key, true, &hash);
    bool map = collection->objectClass == JsObjectClass_Map;
    if (JsEntry* entry = findHashed(collection, key, hash)) {
        if (map) {
            jsWriteBarrier(entry);
            entry->value = value;
        }
        return;
    }
    JsCollectionIndex* index = indexOf(collection);
    // The table grows before the entry is live, since growing places every live entry.
    reserve(index, collection->length + 1);
    JsEntry* sentinel = entryCreate(jsCellHeap(collection));
    JsEntry* entry = index->sentinel;
    jsWriteBarrier(entry);
    entry->hash = hash;
    entry->key = key;
    entry->value = map ? value : kJsUndefined;
    entry->next = sentinel;
    sentinel->previous = entry;
    index->sentinel = sentinel;
    place(index, entry);
    ++collection->length;
}

// The entry leaves the table and the list, and keeps its next for an iterator that stands on it.
bool jsCollectionDelete(JsInternalObject* collection, PrJsValue key) {
    JsEntry* entry = jsCollectionFind(collection, key);
    if (entry == nullptr)
        return false;
    JsCollectionIndex* index = collection->collectionIndex;
    unplace(index, entry);
    JsEntry* previous = entry->previous;
    if (previous != nullptr) {
        jsWriteBarrier(previous);
        previous->next = entry->next;
    } else {
        jsWriteBarrier(collection);
        index->first = entry->next;
    }
    entry->next->previous = previous;
    entry->key = kJsHole;
    entry->value = kJsUndefined;
    entry->previous = nullptr;
    --collection->length;
    return true;
}

// Every entry is deleted, and keeps its next, so that an iterator that is running goes on to the entries added after.
void jsCollectionClear(JsInternalObject* collection) {
    JsCollectionIndex* index = collection->collectionIndex;
    if (index == nullptr)
        return;
    for (JsEntry* entry = index->first; entry != index->sentinel; entry = entry->next) {
        entry->key = kJsHole;
        entry->value = kJsUndefined;
        entry->previous = nullptr;
    }
    jsWriteBarrier(collection);
    index->first = index->sentinel;
    index->sentinel->previous = nullptr;
    prMemoryFree(index->slots);
    index->slots = nullptr;
    index->mask = 0;
    collection->length = 0;
}

void jsCollectionFinalize(JsInternalObject* collection) {
    JsCollectionIndex* index = collection->collectionIndex;
    if (index == nullptr)
        return;
    prMemoryFree(index->slots);
    prMemoryFree(index);
    collection->collectionIndex = nullptr;
}

JsInternalObject* jsCollectionIterator(JsRealm* realm, JsInternalObject* collection, PrJsIterationKind kind) {
    bool isMap = collection->objectClass == JsObjectClass_Map;
    JsInternalObject* iterator = jsObjectCreateAs<JsInternalObject>(realm->heap,
        isMap ? realm->mapIteratorPrototype : realm->setIteratorPrototype,
        isMap ? JsObjectClass_MapIterator : JsObjectClass_SetIterator);
    // The iterator stands on the first entry, or on the sentinel, which an entry that is added later fills.
    iterator->entry = indexOf(collection)->first;
    iterator->magic = kind;
    return iterator;
}

bool jsCollectionForEach(JsRealm* realm, JsInternalObject* collection, PrJsValue callback, PrJsValue thisArg,
        PrJsValue receiver) {
    JsObject* function = jsObjectOf(callback);
    if (function == nullptr || !jsIsCallable(function))
        return jsThrow(realm, PrJsErrorKind_TypeError, "forEach takes a function");
    bool map = collection->objectClass == JsObjectClass_Map;
    // The entries added while it runs are visited too. The entry that the callback is given stays in the scope while
    // the callback runs, which may delete it, so that its next leads on.
    JsHeap* heap = realm->heap;
    uint32_t kept = heap->scope.count;
    for (JsEntry* entry = jsCollectionFirst(collection); entry != nullptr; entry = jsEntryLive(entry->next)) {
        jsScopeRestore(heap, kept);
        heap->scope.push(entry);
        PrJsValue args[3] = {map ? entry->value : entry->key, entry->key, receiver};
        PrJsValue ignored = kJsUndefined;
        if (!jsCall(realm, callback, thisArg, args, 3, &ignored))
            return false;
    }
    return true;
}

void jsCollectionInit(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    JsObject* map = defineCollection(realm, "Map", JsObjectClass_Map, JsObjectClass_MapIterator,
        &realm->mapIteratorPrototype);
    realm->mapPrototype = map;
    JsObject* mapConstructor = jsObjectOf(*jsFindOwn(heap, map, jsKeyName(heap->nameConstructor)).value);
    method(realm, mapConstructor, "groupBy", 2, mapGroupBy);
    method(realm, map, "get", 1, mapAccess, 0);
    method(realm, map, "set", 2, mapAccess, 1);
    method(realm, map, "has", 1, mapAccess, 2);
    method(realm, map, "delete", 1, mapAccess, 3);
    method(realm, map, "getOrInsert", 2, mapGetOrInsert, 0);
    method(realm, map, "getOrInsertComputed", 2, mapGetOrInsert, 1);
    method(realm, map, "keys", 0, collectionIterator, JsObjectClass_Map | (PrJsIterationKind_Keys << 8));
    method(realm, map, "values", 0, collectionIterator, JsObjectClass_Map | (PrJsIterationKind_Values << 8));
    // Map.prototype.entries (ecma262/#sec-map.prototype.entries) is its Symbol.iterator (ecma262/#sec-symbol.iterator).
    JsNativeObject* entries = method(realm, map, "entries", 0, collectionIterator,
        JsObjectClass_Map | (PrJsIterationKind_Entries << 8));
    jsDefineOwn(heap, map, jsWellKnownKey(heap, JsWellKnown_Iterator), jsCellValue(entries), JsPropertyFlag_Hidden);

    JsObject* set = defineCollection(realm, "Set", JsObjectClass_Set, JsObjectClass_SetIterator,
        &realm->setIteratorPrototype);
    realm->setPrototype = set;
    method(realm, set, "add", 1, setAccess, 0);
    method(realm, set, "has", 1, setAccess, 1);
    method(realm, set, "delete", 1, setAccess, 2);
    method(realm, set, "union", 1, setOperation, SetOperation_Union);
    method(realm, set, "intersection", 1, setOperation, SetOperation_Intersection);
    method(realm, set, "difference", 1, setOperation, SetOperation_Difference);
    method(realm, set, "symmetricDifference", 1, setOperation, SetOperation_SymmetricDifference);
    method(realm, set, "isSubsetOf", 1, setOperation, SetOperation_IsSubsetOf);
    method(realm, set, "isSupersetOf", 1, setOperation, SetOperation_IsSupersetOf);
    method(realm, set, "isDisjointFrom", 1, setOperation, SetOperation_IsDisjointFrom);
    method(realm, set, "entries", 0, collectionIterator, JsObjectClass_Set | (PrJsIterationKind_Entries << 8));
    // Set.prototype.keys (ecma262/#sec-set.prototype.keys) is its values, which is its Symbol.iterator
    // (ecma262/#sec-symbol.iterator).
    JsNativeObject* values = method(realm, set, "values", 0, collectionIterator,
        JsObjectClass_Set | (PrJsIterationKind_Values << 8));
    jsDefineNamed(realm, set, "keys", jsCellValue(values), JsPropertyFlag_Hidden);
    jsDefineOwn(heap, set, jsWellKnownKey(heap, JsWellKnown_Iterator), jsCellValue(values), JsPropertyFlag_Hidden);

    JsObject* weakMap = defineWeak(realm, "WeakMap", JsObjectClass_WeakMap);
    realm->weakMapPrototype = weakMap;
    method(realm, weakMap, "get", 1, weakAccess, JsObjectClass_WeakMap | (0 << 8));
    method(realm, weakMap, "set", 2, weakAccess, JsObjectClass_WeakMap | (1 << 8));
    method(realm, weakMap, "has", 1, weakAccess, JsObjectClass_WeakMap | (2 << 8));
    method(realm, weakMap, "delete", 1, weakAccess, JsObjectClass_WeakMap | (3 << 8));
    method(realm, weakMap, "getOrInsert", 2, weakMapGetOrInsert, 0);
    method(realm, weakMap, "getOrInsertComputed", 2, weakMapGetOrInsert, 1);
    JsObject* weakSet = defineWeak(realm, "WeakSet", JsObjectClass_WeakSet);
    realm->weakSetPrototype = weakSet;
    method(realm, weakSet, "add", 1, weakAccess, JsObjectClass_WeakSet | (4 << 8));
    method(realm, weakSet, "has", 1, weakAccess, JsObjectClass_WeakSet | (5 << 8));
    method(realm, weakSet, "delete", 1, weakAccess, JsObjectClass_WeakSet | (6 << 8));
}

} // namespace pr_impl
