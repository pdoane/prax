// Applying morx, or mort before it, which stand for GSUB in Apple's fonts
// (https://developer.apple.com/fonts/TrueType-Reference-Manual/RM06/Chap6morx.html).
//
// A chain of subtables has flags that say which of them apply. The features that text asks for change the flags, and
// each stands for a feature type and setting of Apple's.

#pragma once

#include "pr/base.h"
#include "pr/raw_array.h"

#include "text/backends/builtin/src/ot_plan.h"
#include "text/backends/builtin/src/ot_shape.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Appends the flags of each chain of the face to `out`, for text in `locale` with `features` over all of it. The later
// of two features for the same setting wins.
void aatReadChainFlags(const AatFace* face, PrLocale locale, const OtFeature* PR_NULLABLE features, uint32_t count,
    RawArray<uint32_t>* out);

// Applies the subtables to the glyphs. A glyph that they delete stays as kAatDeletedGlyph for kerning to see, which
// sets hasDeleted, in a plan that kerns by Apple's tables.
void aatShapeSubstitute(OtShape* shape);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
