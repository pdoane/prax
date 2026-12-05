// Font hinters: backends that fit glyph outlines to the pixel grid at the size at which they are drawn.
//
// A font reads its design outlines itself, and hints them with the hinter named by its derivation
// (PrFontDerivation::hinter). A font without a hinter draws its design outlines at every size, whatever its hinting
// setting. Hinters are created by prFontHinterCreate (pr/font_select.h) or by a backend's constructor.

#pragma once

#include "pr/base.h"
#include "pr/font.h"
#include "pr/path.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Frees the hinter. No font that names it may remain.
void prFontHinterDestroy(PrFontHinter* PR_NULLABLE hinter);

// Appends to `out` the outline of the glyph of the font's design at its axis values, fitted by `hinting` to a size of
// `pixelsPerEm` pixels per em of the design, in ems of the design with y down. `embolden` grows the outline outward by
// that many ems on each side, after it is fitted. Returns false if the hinter fits no outline for the glyph, and
// appends nothing; the font then draws its design outline. `hinting` is not None, and `pixelsPerEm` is above zero.
bool prFontHinterOutline(PrFontHinter* hinter, const PrFont* font, uint16_t glyph, float pixelsPerEm,
    PrFontHinting hinting, float embolden, PrPath* out);

// Gets the advance of the glyph fitted by `hinting` to `pixelsPerEm` pixels per em of the design, in pixels. Returns
// false if the hinter fits no advance for the glyph.
bool prFontHinterAdvance(PrFontHinter* hinter, const PrFont* font, uint16_t glyph, float pixelsPerEm,
    PrFontHinting hinting, float* out);

// Drops what the hinter keeps for the font of `fontId` (prFontId), which is being freed.
void prFontHinterForget(PrFontHinter* hinter, uint64_t fontId);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
