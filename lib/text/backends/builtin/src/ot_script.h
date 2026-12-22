// The rules of a script for its characters, which the lookups of a font rely on.

#pragma once

#include "pr/base.h"

#include "text/backends/builtin/src/ot_shape.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Applies the rules of the script to the characters: what they are replaced with before they have glyphs, and the
// features that each takes for its place in its word or syllable.
void otShapePrepare(OtShape* shape);
void otShapeSelectForms(OtShape* shape);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
