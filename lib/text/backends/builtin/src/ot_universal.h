// The syllables of the scripts of the Universal Shaping Engine.

#pragma once

#include "pr/base.h"

#include "text/backends/builtin/src/ot_shape.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Gives the glyphs of each syllable the features that its first glyphs may form a repha with, and those of its place in
// its word.
void otUniversalSelectForms(OtShape* shape);

// Marks the rephas that rphf made, and the prebase forms that pref made.
void otUniversalFindRephas(OtShape* shape);
void otUniversalFindPrebases(OtShape* shape);

// Reorders the syllable [start, end).
void otUniversalReorder(OtShape* shape, uint32_t start, uint32_t end);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
