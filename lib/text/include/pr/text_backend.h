// The interface that text shaper backends implement. Callers use the functions of pr/text.h, which call these. Only
// backends include this header.

#pragma once

#include "pr/base.h"
#include "pr/text.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The functions of a shaper's backend, at the start of its state. Each implements the function of pr/text.h that it is
// named for.
//
// prTextShaperShape passes `shapeFn` a run whose kerning, caps and position are already expressed as features, with the
// font's own features before the run's. Its script is the one that the text starts in, which is Zzzz only for text with
// no script other than Common and Inherited. `shapeFn` appends the glyphs of the run in visual order, in ems of the
// font's design, without the font's size-adjust, and appends none for a default ignorable character that draws nothing.
// prTextShaperShape then scales and marks them. One thread uses a shaper at a time. Threads that shape at the same time
// each use a shaper of their own.
struct PrTextShaper {
    void (*destroyFn)(PrTextShaper* shaper);
    PrStatus (*shapeFn)(PrTextShaper* shaper, const PrTextRun* run, PrTextGlyphBuffer* out);
};

// Drops, from the glyphs at `first` and after, which are of `run`, those with no advance whose cluster starts with a
// default ignorable character. Backends over a shaper that leaves glyphs for such characters call it.
void prTextGlyphBufferDropIgnorables(PrTextGlyphBuffer* buffer, uint32_t first, const PrTextRun* run);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
