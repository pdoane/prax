// Weak references: WeakRef and FinalizationRegistry, and what the weak collections share with them, the JsWeak cells
// that hold their keys.
//
// ecma262 - https://tc39.es/ecma262/#sec-managing-memory

#pragma once

#include "js/src/js_heap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// CanBeHeldWeakly (ecma262/#sec-canbeheldweakly): the value's cell, if it is an object or a symbol that the registry
// does not hold, or null.
JsCell* PR_NULLABLE jsWeakCellOf(PrJsValue value);

// Makes the JsWeak of a weak collection or reference, which `owner` holds as its primitive.
JsWeak* jsWeakCreate(JsHeap* heap, JsObject* owner, JsWeakKind kind);

// The JsWeak that an object of `objectClass` holds, or null if the value is no such object.
JsWeak* PR_NULLABLE jsWeakOf(PrJsValue value, JsObjectClass objectClass);

// The entry of a weak map's or set's key, or kJsNone.
uint32_t jsWeakFind(const JsWeak* weak, const JsCell* key);

// Adds an entry, and marks a key that is an object as weakly held, so that its wrapper keeps its identity. A registry's
// entry joins its token's chain.
void jsWeakAdd(JsWeak* weak, JsCell* key, PrJsValue value, JsCell* PR_NULLABLE token);

// The first of a registry's entries of `token`, or kJsNone, whose chain (JsWeakEntry::sameTokenAfter) has the rest.
uint32_t jsRegistryFirst(const JsWeak* weak, const JsCell* token);

// Rebuilds a registry's chains of entries by token, after its entries moved, as a collection moves them.
void jsRegistryRelinkTokens(JsWeak* weak);

// Removes a weak map's, set's or registry's entry, whose place the last entry takes.
void jsWeakRemove(JsWeak* weak, uint32_t entry);

// Defines WeakRef and FinalizationRegistry.
void jsWeakRefInit(JsRealm* realm);

// Sets the heap's job that runs a registry's cleanup.
void jsWeakRefHeapInit(JsHeap* heap);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
