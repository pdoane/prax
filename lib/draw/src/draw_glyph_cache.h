// The pictures of glyphs that paint themselves: color layers (OpenType COLR), recorded here, and SVG documents and the
// images of bitmap strikes, which glyph decoders record (pr/draw_glyph.h). The planner draws a glyph's picture where
// the glyph lands, from the frame's color atlas or by playing it.

#pragma once

#include "pr/draw_glyph.h"
#include "pr/draw_picture.h"
#include "pr/font.h"

#include "draw/src/draw_glyph.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Records the glyph's color layers into `recorder`, which has begun a picture, in ems with y down from the glyph's
// origin: in the palette's colors, with `foreground`, straight alpha, wherever the font asks for the text color.
// Returns false for a glyph without color layers, which may leave the picture with scopes open.
bool drawGlyphLayers(const PrFont* font, uint16_t glyph, const PrFontPalette* PR_NULLABLE palette, PrColor foreground,
    PrDrawRecorder* recorder);

// A renderer's pictures of glyphs, which keeps each for as long as its plans ask for it. One thread uses it at a time.
struct DrawGlyphCache;

// Creates an empty cache, or frees one. `decoders` record the glyphs of bitmap strikes and SVG documents; a glyph that
// none of them draws has no picture.
DrawGlyphCache* drawGlyphCacheCreate(const PrDrawGlyphDecoderSet* PR_NULLABLE decoders);
void drawGlyphCacheDestroy(DrawGlyphCache* PR_NULLABLE cache);

// Begins a plan: drops the pictures that no plan asked for over the last few plans.
void drawGlyphCacheBegin(DrawGlyphCache* cache);

// A run's palette as the cache keeps pictures by it: the palette, its index, and a hash of its color overrides, found
// once for the run.
struct DrawGlyphPalette {
    const PrFontPalette* PR_NULLABLE palette;
    uint32_t index;
    uint64_t colors;
};

// Returns the palette as the cache keeps pictures by it.
DrawGlyphPalette drawGlyphPaletteOf(const PrFontPalette* PR_NULLABLE palette);

// Returns the picture that the glyph paints itself with at a size at which an em covers `pixelsPerEm` target pixels, or
// null for a glyph that has none. A glyph with color layers is recorded in the palette's colors and `foreground`
// (drawGlyphLayers), and any other by the decoders (prDrawGlyphDecoderDecode). A picture is kept by the glyph and the
// palette, and by the foreground if the glyph takes it, which an SVG document may anywhere; a bitmap's by the strike
// that the size picks; so glyphs drawn alike share it. It stays valid until the next plan begins.
const PrDrawPicture* PR_NULLABLE drawGlyphCachePicture(DrawGlyphCache* cache, const PrFont* font, uint16_t glyph,
    float pixelsPerEm, const DrawGlyphPalette& palette, PrColor foreground);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
