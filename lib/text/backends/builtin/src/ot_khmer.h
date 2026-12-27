// The syllables of Khmer.

#pragma once

#include "pr/base.h"

#include "text/backends/builtin/src/ot_shape.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Reorders the syllable [start, end).
void otKhmerReorder(OtShape* shape, uint32_t start, uint32_t end);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
