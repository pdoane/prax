// The font loading interfaces of CSS in lib/js: FontFace, FontFaceSet, document.fonts and FontFaceSetLoadEvent.
//
// css-font-loading-3 - https://drafts.csswg.org/css-font-loading-3/

#pragma once

#include "css/js/src/css_js_internal.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines the font loading interfaces in the binding's realm, and document.fonts.
void cssJsDefineFonts(PrCssJs* binding);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
