// Array.fromAsync (tc39/proposal-array-from-async): an array of the values of an async iterable, a sync iterable or an
// array-like object, each awaited, which a promise gives.

#pragma once

#include "js/src/js_heap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines Array.fromAsync on the Array constructor.
void jsArrayAsyncInit(JsRealm* realm, JsObject* arrayConstructor);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
