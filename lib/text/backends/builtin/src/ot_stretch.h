// Signs that stretch over the text that they mark, such as the abbreviation mark of Syriac
// (https://learn.microsoft.com/typography/script-development/syriac).
//
// The feature stch splits such a sign into pieces. Every other piece repeats, as often as it takes for the pieces to
// span the word that follows the sign.

#pragma once

#include "pr/base.h"

#include "text/backends/builtin/src/ot_shape.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Marks the pieces that the lookups of stch have just made, and sets the shape's hasStretch if there are any.
void otStretchFind(OtShape* shape);

// Repeats the pieces and spreads them over their words, once every glyph has its position.
void otShapeStretch(OtShape* shape);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
