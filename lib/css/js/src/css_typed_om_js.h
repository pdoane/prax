// The CSS Typed OM's binding to lib/js, which the CSSOM's binding defines in its realm.

#pragma once

#include "css/js/src/css_js_internal.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The class of StylePropertyMap's wrappers, whose handles are Owneds of declaration blocks.
const PrJsHostClass* cssJsStylePropertyMapClass();

// Makes a CSSUnitValue of `number` in `unit`.
PrJsValue cssJsUnitValue(PrJsRealm* realm, double number, PrCssUnit unit);

// Returns true if `value` is a CSSNumericValue.
bool cssJsIsNumeric(PrJsValue value);

// Writes the CSSNumericValue `value` in `unit` to `out` (css-typed-om-1/#dom-cssnumericvalue-to). Returns false if it
// is not a CSSNumericValue, or cannot be written in that unit, with no exception pending unless one interrupted it.
bool cssJsNumericTo(PrCssJs* binding, PrJsValue value, PrCssUnit unit, double* out);

// Returns the CSSNumericValue that `text` parses to (css-typed-om-1/#dom-cssnumericvalue-parse), or undefined if it is
// not one, with no exception pending unless one interrupted it.
PrJsValue cssJsNumericParse(PrCssJs* binding, PrStringView text);

// Defines the CSS Typed OM's interfaces, and its factories on the CSS namespace `css`.
void cssJsDefineTypedOm(PrCssJs* binding, PrJsObject* css);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
