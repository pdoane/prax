// Iteration: the protocol of Symbol.iterator (ecma262/#sec-symbol.iterator) and next, which for-of and the builtins
// that take an iterable follow, and the iterators of arrays and strings.
//
// ecma262 - https://tc39.es/ecma262/#sec-iteration

#pragma once

#include "js/src/js_heap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// An iterator and its next method, which GetIterator (ecma262/#sec-getiterator) reads once.
struct JsIteratorRecord {
    PrJsValue iterator;
    PrJsValue next;
};

// GetIterator (ecma262/#sec-getiterator): calls the value's Symbol.iterator (ecma262/#sec-symbol.iterator), and reads
// the iterator's next.
bool jsGetIterator(JsRealm* realm, PrJsValue value, JsIteratorRecord* out);

// GetIteratorFromMethod (ecma262/#sec-getiteratorfrommethod): calls `method` with the value as the receiver, and reads
// the iterator's next.
bool jsGetIteratorFromMethod(JsRealm* realm, PrJsValue value, PrJsValue method, JsIteratorRecord* out);

// IteratorStep (ecma262/#sec-iteratorstep) and IteratorValue (ecma262/#sec-iteratorvalue): calls next, and writes
// whether the iterator is done, or the value that it gives.
bool jsIteratorStep(JsRealm* realm, const JsIteratorRecord& record, PrJsValue* value, bool* done);

// IteratorClose (ecma262/#sec-iteratorclose) of a normal completion: calls the iterator's return, whose errors throw.
bool jsIteratorClose(JsRealm* realm, PrJsValue iterator);

// IteratorClose (ecma262/#sec-iteratorclose) of a throw completion: calls the iterator's return and ignores what it
// throws, so that the exception that is pending stays the one that the caller throws.
void jsIteratorCloseQuietly(JsRealm* realm, PrJsValue iterator);

// GroupBy (ecma262/#sec-groupby): calls `callback` with each value that `items` gives and its index, and `add` with the
// value and the key that the callback returns, which writes the value to its group. Returns false if any of them threw,
// having closed the iterator. Throws a TypeError if `items` is undefined or null.
bool jsGroupBy(JsRealm* realm, PrJsValue items, PrJsValue callback,
    bool (*add)(void* PR_NULLABLE context, PrJsValue value, PrJsValue key), void* PR_NULLABLE context);

// CreateIteratorResultObject (ecma262/#sec-createiterresultobject): { value, done }.
JsObject* jsIterResult(JsRealm* realm, PrJsValue value, bool done);

// CreateArrayIterator (ecma262/#sec-createarrayiterator): an iterator of `kind` over an array-like object's indices,
// which reads its length at each step.
JsObject* jsArrayIteratorCreate(JsRealm* realm, JsObject* target, PrJsIterationKind kind);

// A host interface's iterator prototype, "<name> Iterator", which inherits %IteratorPrototype%, and whose next reads
// the pairs of the wrapper that an iterator iterates (webidl/#es-iterator-prototype-object).
JsObject* jsPairIteratorPrototype(JsRealm* realm, PrStringView name);

// The entries, keys or values function of a pair iterable interface whose wrappers are of `hostClass`, which makes an
// iterator of `kind` that inherits `prototype`, the interface's iterator prototype (webidl/#es-iterable).
JsObject* jsPairIteratorFunction(JsRealm* realm, PrStringView name, PrJsIterationKind kind,
    const PrJsHostClass* hostClass, JsObject* prototype);

// The forEach function of a pair iterable interface whose wrappers are of `hostClass` (webidl/#es-forEach).
JsObject* jsPairForEachFunction(JsRealm* realm, const PrJsHostClass* hostClass);

// Defines %IteratorPrototype%, the iterators of arrays and strings, and the methods that make them.
void jsIteratorInit(JsRealm* realm);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
