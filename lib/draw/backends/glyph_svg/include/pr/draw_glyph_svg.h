// lib/draw's glyph decoder of SVG documents (OpenType SVG), which lib/svg draws: a decoder that a program creates and
// adds to its set of glyph decoders (prDrawGlyphDecoderSetCreate) to draw such glyphs.

#pragma once

#include "pr/base.h"
#include "pr/compress.h"
#include "pr/draw_glyph.h"
#include "pr/texture_cache.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a decoder of SVG glyphs, which records the SVG document of a glyph that has one (prFontGlyphSvg), and draws
// no other glyph.
//
// The decoder inflates gzip-compressed documents with `compress`, and draws the images of documents from `textures`,
// which must be on the device of the renderer that the decoder serves. Both must outlive the decoder. If one is null,
// the content that needs it draws nothing. The decoder keeps the documents that it parsed most recently, and draws one
// glyph at a time.
PrDrawGlyphDecoder* prDrawGlyphSvgCreate(const PrCompressCodecSet* PR_NULLABLE compress, PrTextureCache* PR_NULLABLE textures);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
