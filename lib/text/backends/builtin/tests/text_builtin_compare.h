// Comparing the built-in shaper with HarfBuzz, whose results fonts are made for.

#pragma once

#include "pr/array.h"
#include "pr/font.h"
#include "pr/string.h"
#include "pr/text.h"
#include "pr/text_builtin.h"
#include "pr/text_harfbuzz.h"
#include "pr/utf8.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

// The two shapers, and the glyphs that each last made.
struct TextComparison {
    PrTextShaper* PR_NONNULL shapers[2];
    PrTextGlyphBuffer* PR_NONNULL glyphs[2];
};

// Creates the shapers of a comparison, or destroys them.
inline TextComparison textComparisonCreate() {
    return TextComparison{
        {prTextBuiltinCreate(), prTextHarfBuzzCreate()},
        {prTextGlyphBufferCreate(), prTextGlyphBufferCreate()},
    };
}
inline void textComparisonDestroy(TextComparison& comparison) {
    for (uint32_t i = 0; i < 2; ++i) {
        prTextGlyphBufferDestroy(comparison.glyphs[i]);
        prTextShaperDestroy(comparison.shapers[i]);
    }
}

// Returns the glyphs of a buffer as text: each glyph's id, cluster, and position of its origin in font units.
inline String textDescribeGlyphs(const PrTextGlyphBuffer* buffer, float unitsPerEm) {
    String out;
    PrVec2 pen{0, 0};
    for (uint32_t i = 0; i < prTextGlyphBufferGlyphCount(buffer); ++i) {
        const PrTextGlyph& glyph = prTextGlyphBufferGlyphs(buffer)[i];
        PrVec2 at = (pen + glyph.offset) * unitsPerEm;
        out.append(format(" {}@{}({:.4},{:.4})", glyph.id, glyph.cluster, double(at.x), double(at.y)));
        pen = pen + glyph.advance;
    }
    out.append(format(" end({:.4},{:.4})", double(pen.x * unitsPerEm), double(pen.y * unitsPerEm)));
    return out;
}

// Returns the code points of `text`, in hexadecimal.
inline String textDescribeCodePoints(PrStringView text) {
    String out;
    for (size_t at = 0; at < text.size;) {
        uint32_t codePoint = 0;
        at += prWtf8Decode(text, at, &codePoint);
        out.append(format(" {:x}", codePoint));
    }
    return out;
}

// Shapes the run with both shapers. Returns an empty string if they place the same glyphs, each within a font unit and
// `advanceError` units more for each glyph before it, or a description of the run and of what each made of it.
inline String textCompareShaping(TextComparison& comparison, const PrTextRun& run, float advanceError = 0) {
    PrStatus status[2];
    for (uint32_t i = 0; i < 2; ++i)
        status[i] = prTextShaperShape(comparison.shapers[i], &run, comparison.glyphs[i]);
    float units = float(prFontMetrics(run.font).unitsPerEm);
    uint32_t count = prTextGlyphBufferGlyphCount(comparison.glyphs[0]);
    bool isSame = status[0] == status[1] && count == prTextGlyphBufferGlyphCount(comparison.glyphs[1]);
    PrVec2 pens[2] = {};
    auto isNear = [&](PrVec2 a, PrVec2 b, uint32_t before) {
        PrVec2 between = (a - b) * units;
        float error = 1.01f + float(before) * advanceError;
        return between.x < error && between.x > -error && between.y < error && between.y > -error;
    };
    for (uint32_t i = 0; isSame && i < count; ++i) {
        const PrTextGlyph& a = prTextGlyphBufferGlyphs(comparison.glyphs[0])[i];
        const PrTextGlyph& b = prTextGlyphBufferGlyphs(comparison.glyphs[1])[i];
        isSame = a.id == b.id && a.cluster == b.cluster && a.flags == b.flags &&
            isNear(pens[0] + a.offset, pens[1] + b.offset, i);
        pens[0] = pens[0] + a.advance;
        pens[1] = pens[1] + b.advance;
    }
    if (isSame && isNear(pens[0], pens[1], count))
        return String();
    return format("{}\n  builtin ({}):{}\n  harfbuzz ({}):{}\n", textDescribeCodePoints(run.text), status[0],
        textDescribeGlyphs(comparison.glyphs[0], units), status[1], textDescribeGlyphs(comparison.glyphs[1], units));
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
