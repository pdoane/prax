// The syllables of the scripts of India that have shaping rules of their own.

#pragma once

#include "pr/base.h"

#include "text/backends/builtin/src/ot_shape.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Finds where each consonant of the run goes, which depends on the forms that the font has of it.
void otIndicPlaceConsonants(OtShape* shape);

// Reorders the syllable [start, end): before the lookups of the basic forms, and after them.
void otIndicReorder(OtShape* shape, uint32_t start, uint32_t end);
void otIndicReorderFinal(OtShape* shape, uint32_t start, uint32_t end);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
