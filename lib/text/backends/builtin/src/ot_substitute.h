// Applying the lookups of GSUB (https://learn.microsoft.com/typography/opentype/spec/gsub).

#pragma once

#include "pr/base.h"

#include "text/backends/builtin/src/ot_shape.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Applies the lookups of GSUB to the glyphs.
void otShapeSubstitute(OtShape* shape);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
