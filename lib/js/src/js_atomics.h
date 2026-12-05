// Atomics (ecma262/#sec-atomics-object): the operations on the elements of an integer typed array that no other agent's
// access interleaves with.
//
// ecma262 - https://tc39.es/ecma262/#sec-atomics-object

#pragma once

#include "js/src/js_heap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines Atomics.
void jsAtomicsInit(JsRealm* realm);

// Settles the promise of Atomics.waitAsync that waits for the timeout (prJsHeapRunTimeout) as "timed-out", unless a
// notify settled it first.
void jsAtomicsTimeout(JsHeap* heap, uint64_t timeout);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
