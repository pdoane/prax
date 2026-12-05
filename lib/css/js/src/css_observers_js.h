// The observers of CSS in lib/js: ResizeObserver and IntersectionObserver, with their entries.
//
// resize-observer-1 - https://drafts.csswg.org/resize-observer-1/
// intersection-observer - https://w3c.github.io/IntersectionObserver/

#pragma once

#include "css/js/src/css_js_internal.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines the observers' interfaces in the binding's realm.
void cssJsDefineObservers(PrCssJs* binding);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
