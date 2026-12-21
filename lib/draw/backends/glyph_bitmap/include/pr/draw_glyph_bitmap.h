// lib/draw's glyph decoder of bitmap strikes (sbix, CBDT), which records a glyph's image from the strike for its size:
// a decoder that a program creates and adds to its set of glyph decoders (prDrawGlyphDecoderSetCreate) to draw such
// glyphs, such as color emoji, with the image codecs that it creates.

#pragma once

#include "pr/base.h"
#include "pr/draw_glyph.h"
#include "pr/image.h"
#include "pr/texture_cache.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a decoder of bitmap glyphs, which draws no other glyph. It records a glyph's image from the font's strike for
// the size that the renderer asks for (prFontGlyphImage) as a rectangle over the image's bounds, mirrored where the
// strike mirrors it, filled with the image's texture at every mip level, which `textures` realizes from what `codec`
// decodes. Both must outlive the decoder, and `textures` must be on the device of the renderer that the decoder serves.
//
// The decoder keeps the sources of the images that it opened most recently, so that a glyph that a renderer records
// again draws the texture that the cache holds. A picture draws its image once the texture arrives: nothing asks for
// the texture again, so the decoder asks at high priority, which starts its realization at once.
PrDrawGlyphDecoder* prDrawGlyphBitmapCreate(const PrImageCodecSet* codec, PrTextureCache* textures);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
