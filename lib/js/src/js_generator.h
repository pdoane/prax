// Generators and async generators: the objects that generator functions make, which run their function's code a yield
// at a time, and the intrinsics of their kind.
//
// ecma262 - https://tc39.es/ecma262/#sec-generator-objects

#pragma once

#include "js/src/js_heap.h"
#include "js/src/js_iterator.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Resumes an async generator's frame with what it receives, at its start, a yield or an await, and completes its
// requests by what the frame does: AsyncGeneratorResume (ecma262/#sec-asyncgeneratorresume), and an Await's resumption.
// `mode` is a JsResume. Returns false only if the heap terminates.
bool jsAsyncGeneratorResume(JsRealm* realm, JsInternalObject* generator, PrJsValue value, uint8_t mode);

// GetIterator (ecma262/#sec-getiterator) of the async kind: the value's Symbol.asyncIterator, or an async iterator of
// its sync iterator (ecma262/#sec-createasyncfromsynciterator).
bool jsGetAsyncIterator(JsRealm* realm, PrJsValue value, JsIteratorRecord* out);

// CreateAsyncFromSyncIterator (ecma262/#sec-createasyncfromsynciterator): an async iterator of a sync iterator.
bool jsCreateAsyncFromSyncIterator(JsRealm* realm, const JsIteratorRecord& sync, JsIteratorRecord* out);

// Defines %GeneratorFunction%, %AsyncFunction% and %AsyncGeneratorFunction%, their prototypes, %GeneratorPrototype%,
// %AsyncGeneratorPrototype%, %AsyncIteratorPrototype% and %AsyncFromSyncIteratorPrototype%. The constructors inherit
// the Function constructor, whose native makes a generator function by the magic 1, an async function by 2, and an
// async generator function by 3.
void jsGeneratorInit(JsRealm* realm, JsObject* functionConstructor);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
