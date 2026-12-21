// What the writers of documents share: the text that formats are written in, and the images and gradients that they
// hold as straight sRGB.

#pragma once

#include "pr/draw.h"
#include "pr/draw_lower.h"
#include "pr/draw_translate.h"
#include "pr/hash.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/text_buffer.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Appends a number to `out`, as drawWriterRound rounds it, in the fixed notation that every format reads: its integer
// digits, and its fraction's digits up to the last that is not zero, through integer arithmetic. A number that is not
// finite is written as 0, and a magnitude past what 64 bits hold at `decimals` places, at most 9, keeps only its
// integer part, up to 9e18.
void drawWriterAppendNumber(PrTextBuffer& out, double value, uint32_t decimals = 4);

// Returns the number that drawWriterAppendNumber writes for `value` at `decimals` places.
double drawWriterRound(double value, uint32_t decimals = 4);

// Appends `value` in hexadecimal, as two digits for each of `bytes` bytes, most significant first.
void drawWriterAppendHex(PrTextBuffer& out, uint64_t value, uint32_t bytes);

// Returns the straight-alpha color clamped to [0, 1], as a format without extended range holds it.
PrColor drawWriterClamp(PrColor color);

// Returns true if the keys name the same texels; a key of rendered texels matches no other key.
inline bool drawWriterImageKeyEquals(const PrDrawTranslateImageKey& a, const PrDrawTranslateImageKey& b) {
    return a.texture.id != 0 && prMemEquals(&a, &b, sizeof(a));
}

// Returns the hash of the key, for a hash index.
inline uint32_t drawWriterImageKeyHash(const PrDrawTranslateImageKey& key) {
    return uint32_t(prHashBytes(&key, sizeof(key), 0));
}

// Writes the image's pixels to `out` as straight-alpha sRGB Rgba8 (prImageConvert). Returns true if any pixel is not
// opaque.
bool drawWriterImageRgba8(const PrDrawTranslateImage& image, RawArray<uint8_t>& out);

// The colors per unit of a gradient's parameter in a ramp's pieces that mix nonlinearly, as a format's stops hold them
// (prDrawGradientStops).
constexpr uint32_t kDrawWriterRampResolution = 64;

} // namespace pr_impl

PR_ASSUME_NONNULL_END
