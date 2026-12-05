// Explicit resource management: the resources that a DisposableStack, an AsyncDisposableStack or a scope's using
// declarations hold, and their disposal (ecma262/#sec-disposeresources), which a stack, its async counterpart and the
// code of a using declaration's scope each drive to its awaits and its end.
//
// tc39/proposal-explicit-resource-management - https://tc39.es/proposal-explicit-resource-management/

#pragma once

#include "js/src/js_heap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The hint of a resource (ecma262/#sec-disposableresource-records): whether its method is Symbol.dispose's or
// Symbol.asyncDispose's.
enum {
    JsDisposeHint_Sync,
    JsDisposeHint_Async,
};
typedef uint8_t JsDisposeHint;

// A new DisposeCapability (tc39/proposal-explicit-resource-management/#sec-newdisposecapability), which no script
// reaches.
JsInternalObject* jsDisposeCapabilityCreate(JsHeap* heap);

// AddDisposableResource (ecma262/#sec-adddisposableresource) of a value, whose Symbol.dispose or Symbol.asyncDispose is
// its method: throws a TypeError for a value without one. A sync value that is undefined or null adds nothing, and an
// async one adds a resource without a method, which awaits once.
bool jsAddDisposableResource(JsRealm* realm, JsInternalObject* capability, PrJsValue value, JsDisposeHint hint);

// Begins DisposeResources (ecma262/#sec-disposeresources) of the capability with a completion that threw `value` if
// `thrown`, and is normal otherwise.
void jsDisposeBegin(JsInternalObject* capability, bool thrown, PrJsValue value);

// Disposes of the capability's resources, last first, until one needs an await: writes whether it does and the value to
// await, and leaves the disposal where it stands. What a method throws joins the completion, as a SuppressedError of
// what it throws over what the completion threw. Returns false only for an exception that stops script.
bool jsDisposeStep(JsRealm* realm, JsInternalObject* capability, bool* awaits, PrJsValue* awaited);

// Gives the disposal what its await settled with: a rejection joins the completion as a method's error does.
void jsDisposeAwaited(JsRealm* realm, JsInternalObject* capability, bool rejected, PrJsValue value);

// Ends the disposal: writes the completion, whether it threw and its value, and empties the capability.
void jsDisposeEnd(JsInternalObject* capability, bool* thrown, PrJsValue* value);

// Defines DisposableStack, AsyncDisposableStack, Iterator.prototype's Symbol.dispose and %AsyncIteratorPrototype%'s
// Symbol.asyncDispose. %AsyncIteratorPrototype% must exist.
void jsDisposeInit(JsRealm* realm);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
