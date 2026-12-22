// Spelling the characters of a run with those that its font has.

#pragma once

#include "pr/base.h"

#include "text/backends/builtin/src/ot_shape.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Orders the marks of each base, and composes or decomposes characters to those that the font has glyphs for. Gives
// each character its glyph.
void otShapeNormalize(OtShape* shape);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
