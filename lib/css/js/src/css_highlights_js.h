// The custom highlights of CSS in lib/js: Highlight, HighlightRegistry and CSS.highlights.
//
// css-highlight-api-1 - https://drafts.csswg.org/css-highlight-api-1/

#pragma once

#include "css/js/src/css_js_internal.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines Highlight and HighlightRegistry in the binding's realm, and highlights on the namespace object `css`.
void cssJsDefineHighlights(PrCssJs* binding, PrJsObject* css);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
