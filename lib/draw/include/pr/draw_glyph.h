// Glyphs as a consumer draws them: the position at which a run places each glyph, the glyph's outline, and the decoders
// that record the glyphs that a font holds as pictures.

#pragma once

#include "pr/base.h"
#include "pr/color.h"
#include "pr/draw_picture.h"
#include "pr/font.h"
#include "pr/geom.h"
#include "pr/path.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Returns the position at which the run places glyph `index`. This is the transform from the glyph's ems to the run's
// space, including the font's oblique.
PrAffine2 prDrawGlyphTransform(const PrFontGlyphRun* run, uint32_t index);

// Appends the outline of glyph `index` to `out`, in the run's space, as the font renders it. The outline fills with the
// nonzero rule. Returns false for a glyph with no outline. `toTarget` maps the run's space to target pixels. If the
// font hints and `toTarget` places the glyph without rotation or skew, the outline fits the em's size in the target. A
// null `toTarget` gives the unhinted outline.
bool prDrawGlyphPath(const PrFontGlyphRun* run, uint32_t index, const PrAffine2* PR_NULLABLE toTarget, PrPath* out);

// ---------------------------------------------------------------------------------------------------------------------
// Glyph decoders

// A glyph decoder records the glyphs of one format that a font holds as pictures, other than its outlines and its color
// layers, which lib/draw draws itself: the images of bitmap strikes (prFontGlyphImage, lib/draw_glyph_bitmap's decoder)
// or SVG documents (prFontGlyphSvg, lib/svg's). Each decoder is created by the library of its format, and a program
// composes the decoders that it creates into a set (prDrawGlyphDecoderSetCreate), so that only the formats that it
// draws are linked into it. Decoders are implemented through pr/draw_glyph_backend.h.
//
// An image that a decoder records is a texture that its owner keeps current (PrTexture), so a picture that it records
// stays valid while the image arrives. A decoder and a set may be used from any number of threads at once.
typedef struct PrDrawGlyphDecoder PrDrawGlyphDecoder;

// Decoders in priority order (prDrawGlyphDecoderSetCreate).
typedef struct PrDrawGlyphDecoderSet PrDrawGlyphDecoderSet;

// Records the glyph's picture into `recorder`, which has begun a picture, in ems with y down from the glyph's origin,
// for drawing at a size at which an em covers `pixelsPerEm` target pixels. An SVG document takes its colors from the
// palette's entries, and its text color from `foreground`, straight alpha. An image is the strike's for that size, so a
// picture depends on the size only through the strike that it picks. Returns false, having recorded nothing, for a
// glyph that the decoder does not draw.
bool prDrawGlyphDecoderDecode(PrDrawGlyphDecoder* decoder, const PrFont* font, uint16_t glyph, float pixelsPerEm,
    const PrFontPalette* PR_NULLABLE palette, PrColor foreground, PrDrawRecorder* recorder);

// Frees a decoder that no set owns.
void prDrawGlyphDecoderDestroy(PrDrawGlyphDecoder* PR_NULLABLE decoder);

// Creates a set of `count` decoders, in priority order, and takes ownership of them. The set does not change once it is
// created, so any thread may use it. A glyph is recorded by the first decoder that draws the font's data for it. A
// renderer, and anything that draws glyphs through one, takes the set from its caller (PrDrawRendererOptions).
PrDrawGlyphDecoderSet* prDrawGlyphDecoderSetCreate(PrDrawGlyphDecoder* PR_NONNULL const* PR_NULLABLE decoders, uint32_t count);

// Frees the set and its decoders.
void prDrawGlyphDecoderSetDestroy(PrDrawGlyphDecoderSet* PR_NULLABLE set);

// Records the glyph's picture with the first decoder of the set that draws it (prDrawGlyphDecoderDecode). Returns
// false, having recorded nothing, if none does.
bool prDrawGlyphDecoderSetDecode(const PrDrawGlyphDecoderSet* set, const PrFont* font, uint16_t glyph,
    float pixelsPerEm, const PrFontPalette* PR_NULLABLE palette, PrColor foreground, PrDrawRecorder* recorder);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
