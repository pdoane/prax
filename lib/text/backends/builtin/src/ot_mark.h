// Placing marks for a font that has no anchors for them, by the bounds of the glyphs.
//
// A mark is put where its combining class says: centered over or under its base, or at a corner of it. Marks on the
// same side stack.

#pragma once

#include "pr/base.h"

#include "text/backends/builtin/src/ot_shape.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Places every mark by its base, and takes its advance.
void otShapePlaceMarks(OtShape* shape);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
