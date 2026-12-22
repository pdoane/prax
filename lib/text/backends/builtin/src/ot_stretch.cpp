#include "text/backends/builtin/src/ot_stretch.h"

#include "pr/unicode.h"

#include "text/backends/builtin/src/ot_lookup.h"

namespace pr_impl {

namespace {

// The most glyphs that one sign becomes.
constexpr uint32_t kMaxPieces = 256;

bool isPiece(const OtGlyph& glyph) {
    return glyph.form == OtForm_StretchFixed || glyph.form == OtForm_StretchRepeated;
}

// Returns true if a sign before the glyph spans it: it is of a word, a number or a symbol.
bool isSpanned(const OtGlyph& glyph) {
    if ((glyph.traits & OtTrait_Ignorable) != 0)
        return true;
    switch (prUnicodeGeneralCategory(glyph.codePoint)) {
        case PrUnicodeGeneralCategory_ModifierLetter:
        case PrUnicodeGeneralCategory_OtherLetter:
        case PrUnicodeGeneralCategory_NonspacingMark:
        case PrUnicodeGeneralCategory_SpacingMark:
        case PrUnicodeGeneralCategory_EnclosingMark:
        case PrUnicodeGeneralCategory_DecimalNumber:
        case PrUnicodeGeneralCategory_LetterNumber:
        case PrUnicodeGeneralCategory_OtherNumber:
        case PrUnicodeGeneralCategory_MathSymbol:
        case PrUnicodeGeneralCategory_CurrencySymbol:
        case PrUnicodeGeneralCategory_ModifierSymbol:
        case PrUnicodeGeneralCategory_OtherSymbol:
        case PrUnicodeGeneralCategory_PrivateUse:
        case PrUnicodeGeneralCategory_Unassigned:
            return true;
        default:
            return false;
    }
}

} // namespace

void otStretchFind(OtShape* shape) {
    OtGlyph* data = shape->glyphs.storage.data;
    for (uint32_t i = 0; i < shape->glyphs.end; ++i) {
        if ((data[i].flags & OtGlyphFlag_Multiplied) == 0)
            continue;
        data[i].form = otLigatureComponent(data[i]) % 2 != 0 ? OtForm_StretchRepeated : OtForm_StretchFixed;
        shape->hasStretch = true;
    }
}

void otShapeStretch(OtShape* shape) {
    RawArray<OtGlyph> glyphs{};
    RawArray<OtPosition> positions{};
    const OtGlyph* data = shape->glyphs.storage.data;
    const OtPosition* from = shape->positions.data;
    uint32_t count = shape->glyphs.end;
    auto widthOf = [&](const OtGlyph& glyph) {
        return otPlanGlyph(shape->plan, shape->font, shape->face, glyph.id).advance;
    };
    bool isBackward = shape->direction == PrTextDirection_Rtl;
    for (uint32_t start = 0; start < count;) {
        if (!isPiece(data[start])) {
            glyphs.push(data[start]);
            positions.push(from[start]);
            ++start;
            continue;
        }
        uint32_t end = start;
        int64_t fixedWidth = 0;
        int64_t repeatedWidth = 0;
        uint32_t repeatedCount = 0;
        for (; end < count && isPiece(data[end]); ++end) {
            bool isRepeated = data[end].form == OtForm_StretchRepeated;
            (isRepeated ? repeatedWidth : fixedWidth) += widthOf(data[end]);
            repeatedCount += isRepeated;
        }
        int64_t remaining = -fixedWidth;
        for (uint32_t i = end; i < count && !isPiece(data[i]) && isSpanned(data[i]); ++i)
            remaining += from[i].xAdvance;

        // Each repeated piece is drawn once and `copies` times more. If those fall short, one more of each fits by
        // overlapping them all.
        int64_t copies = 0;
        int64_t overlap = 0;
        int64_t margin = remaining / 2;
        if (repeatedWidth > 0 && remaining > repeatedWidth) {
            copies = remaining / repeatedWidth - 1;
            if (repeatedWidth * (copies + 1) < remaining) {
                ++copies;
                overlap = ((copies + 1) * repeatedWidth - remaining) / (copies * repeatedCount);
            }
            margin = overlap > 0 ? 0 : margin;
        }
        uint32_t pieceCount = end - start;
        int64_t most = repeatedCount != 0 && pieceCount < kMaxPieces ? (kMaxPieces - pieceCount) / repeatedCount : 0;
        copies = copies < most ? copies : most;

        int64_t offset = margin;
        for (uint32_t i = start; i < end; ++i) {
            int64_t times = data[i].form == OtForm_StretchRepeated ? copies + 1 : 1;
            for (int64_t n = 0; n < times; ++n) {
                int64_t step = widthOf(data[i]) - (n > 0 ? overlap : 0);
                if (isBackward)
                    offset -= step;
                OtPosition position = from[i];
                position.xAdvance = 0;
                position.xOffset = int32_t(offset);
                glyphs.push(data[i]);
                positions.push(position);
                if (!isBackward)
                    offset += step;
            }
        }
        start = end;
    }
    shape->glyphs.storage.reset();
    shape->positions.reset();
    shape->glyphs.storage = glyphs;
    shape->positions = positions;
    shape->glyphs.end = glyphs.count;
}

} // namespace pr_impl
