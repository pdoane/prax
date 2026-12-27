// Prax's own shaper, which applies the OpenType layout tables of a font.

#pragma once

#include "pr/base.h"
#include "pr/text.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a shaper that applies the glyph substitutions and positioning of a font's OpenType tables (GSUB, GPOS and
// GDEF, and kern for a font whose GPOS kerns nothing), at the font's variation instance, by the rules that OpenType has
// for the run's script.
PrTextShaper* prTextBuiltinCreate(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
