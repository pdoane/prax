// Positioning by Apple's tables: kerx, which stands for GPOS (https://developer.apple.com/fonts/TrueType-Reference-
// Manual/RM06/Chap6kerx.html), the kern table that it replaced, which OpenType fonts have too, and trak.

#pragma once

#include "pr/base.h"

#include "text/backends/builtin/src/ot_shape.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Adjusts the positions of the glyphs by the subtables of the plan's kerns, and attaches those that they attach.
void aatShapeKern(OtShape* shape);

// Adds to the glyphs the space that the font puts between glyphs at the size of the run.
void aatShapeTrack(OtShape* shape);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
