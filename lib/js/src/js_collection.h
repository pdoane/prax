// Map and Set, and their iterators.
//
// ecma262 - https://tc39.es/ecma262/#sec-keyed-collections

#pragma once

#include "js/src/js_heap.h"
#include "js/src/js_iterator.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A Map's or a Set's entries, a list in the order of addition (JsEntry), and the index that finds an entry by its key's
// hash: a table of the live entries with open addressing, which a deletion leaves without a tombstone, so that neither
// the list nor the table ever needs a pass that reclaims what deletions leave. The collector frees a deleted entry once
// no iterator reaches it. The table holds only entries of the list, so it is not traced.
struct JsCollectionIndex {
    JsEntry* first;                          // the oldest live entry, or the sentinel
    JsEntry* sentinel;                       // the end of the list, which the next entry that is added fills
    JsEntry* PR_NULLABLE* PR_NULLABLE slots; // by hash, the live entries, at most half of the slots
    uint32_t mask;                           // the slots' count, a power of two, less one, or 0 without slots
};

// A new empty Map or Set of the realm.
JsInternalObject* jsCollectionCreate(JsRealm* realm, bool map);

// The entry of a Map or a Set whose key is SameValueZero (ecma262/#sec-samevaluezero) to `key`, or null.
JsEntry* PR_NULLABLE jsCollectionFind(const JsInternalObject* collection, PrJsValue key);

// The first live entry of a Map or a Set, or null for an empty one.
JsEntry* PR_NULLABLE jsCollectionFirst(const JsInternalObject* collection);

// The first live entry at or after `entry` in its list, live or deleted, or null at its end.
JsEntry* PR_NULLABLE jsEntryLive(JsEntry* PR_NULLABLE entry);

// Sets a Map's entry, or adds a Set's value, as set and add do. A Set ignores `value`.
void jsCollectionSet(JsInternalObject* collection, PrJsValue key, PrJsValue value);

// Deletes the entry of `key`, as delete does. Returns false if there is none.
bool jsCollectionDelete(JsInternalObject* collection, PrJsValue key);

// Deletes every entry, as clear does.
void jsCollectionClear(JsInternalObject* collection);

// Frees a Map's or a Set's index, as the collector frees the collection. Its entries are cells of their own.
void jsCollectionFinalize(JsInternalObject* collection);

// A new iterator of a Map or a Set, as its keys, values and entries make one.
JsInternalObject* jsCollectionIterator(JsRealm* realm, JsInternalObject* collection, PrJsIterationKind kind);

// Calls `callback` with each entry's value, its key, and `receiver`, with `thisArg` as the receiver of the call, as
// forEach does: an entry that is added while it runs is visited, and one that is deleted before it is reached is not.
bool jsCollectionForEach(JsRealm* realm, JsInternalObject* collection, PrJsValue callback, PrJsValue thisArg, PrJsValue receiver);

// Defines Map, Set, WeakMap and WeakSet, their prototypes, and the prototypes of Map's and Set's iterators.
void jsCollectionInit(JsRealm* realm);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
