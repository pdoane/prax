// The CSS Typed OM's binding to lib/js, which the CSSOM's binding defines in its realm.

#pragma once

#include "css/js/src/css_js_internal.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The class of StylePropertyMap's wrappers, whose handles are Owneds of declaration blocks.
const PrJsHostClass* cssJsStylePropertyMapClass();

// Defines the CSS Typed OM's interfaces, and its factories on the CSS namespace `css`.
void cssJsDefineTypedOm(PrCssJs* binding, PrJsObject* css);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
