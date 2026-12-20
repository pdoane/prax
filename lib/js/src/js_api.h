// Definitions of the opaque types of the C API (pr/js.h). Each one is the engine's internal type, so the sources that
// implement the API can convert between the two.

#pragma once

#include "pr/js.h"

#include "js/src/js_heap.h"
#include "js/src/js_interp.h"
#include "js/src/js_serialize.h"

PR_ASSUME_NONNULL_BEGIN

// The opaque types, each derived from the internal type that it stands for.
struct PrJsObject : pr_impl::JsObject {};
struct PrJsHeap : pr_impl::JsHeap {};
struct PrJsRoot : pr_impl::JsRoot {};
struct PrJsTracer : pr_impl::JsTracer {};
struct PrJsRealm : pr_impl::JsRealm {};
struct PrJsJob : pr_impl::JsJob {};
struct PrJsCall : pr_impl::JsCallInfo {};
struct PrJsSerialWriter : pr_impl::JsSerialWriter {};
struct PrJsSerialReader : pr_impl::JsSerialReader {};

namespace pr_impl {

// The C API's object of an engine's object, of whatever family.
inline PrJsObject* PR_NULLABLE jsApiObject(JsObject* PR_NULLABLE object) {
    return static_cast<PrJsObject*>(object);
}

// Makes a host function throw a TypeError when it is called, or constructed, with fewer than `count` arguments, as a
// Web IDL operation or constructor does with fewer than it requires (PrJsMemberFlag_RequiresArguments).
inline void jsRequireArguments(PrJsObject* function, uint32_t count) {
    JsNativeObject* native = jsAs<JsNativeObject>(function);
    PR_ASSERT(native->hostFn != nullptr);
    native->magic = count;
}
} // namespace pr_impl

PR_ASSUME_NONNULL_END
