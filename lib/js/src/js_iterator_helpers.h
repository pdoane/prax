// Iterator helpers: the Iterator constructor (ecma262/#sec-iterator-constructor), its functions, and the methods of
// Iterator.prototype that iterate an iterator lazily or to its end.
//
// ecma262 - https://tc39.es/ecma262/#sec-iterator-objects

#pragma once

#include "js/src/js_heap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines Iterator, its functions, the helpers of %IteratorPrototype% (ecma262/#sec-iterator.prototype), and
// %IteratorHelperPrototype% and %WrapForValidIteratorPrototype%. %IteratorPrototype% must exist (jsIteratorInit).
void jsIteratorHelpersInit(JsRealm* realm);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
