// The engine's side of host classes (pr/js_class.h): the classes that a realm makes once something needs them.

#pragma once

#include "js/src/js_heap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The prototype of the realm's wrappers of a host class, as jsHostPrototype finds it, once the realm makes the class
// that the host class belongs to.
JsObject* PR_NULLABLE jsHostPrototypeMade(JsRealm* realm, const PrJsHostClass* hostClass);

// Frees what an extension that waits for its class owns.
void jsClassExtensionReset(JsClassExtension* extension);

// Returns true if a value is the placeholder of a class that the realm has yet to make, which a property holds in place
// of its constructor.
bool jsClassIsPlaceholder(PrJsValue value);

// Makes the objects of the class that a placeholder stands for, which takes the placeholder's place on its holder.
void jsClassBuildFor(PrJsValue placeholder);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
