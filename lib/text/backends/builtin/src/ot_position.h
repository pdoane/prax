// Applying the lookups of GPOS and the kern table (https://learn.microsoft.com/typography/opentype/spec/gpos).

#pragma once

#include "pr/base.h"

#include "text/backends/builtin/src/ot_shape.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Gives each glyph its position: its own advance, adjusted by the lookups of GPOS or by the kern table.
void otShapePosition(OtShape* shape);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
