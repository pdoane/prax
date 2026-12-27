// Reading a face: characters, glyph classes and lookups.

#include "text/backends/builtin/src/ot_face.h"

#include "pr/alloc.h"
#include "pr/unicode.h"
#include "pr/unicode_bidi.h"

namespace pr_impl {

namespace {

// The hyphen, and the one that forbids a line break, which is shown as the first where the font lacks it.
constexpr uint32_t kHyphen = 0x2010;
constexpr uint32_t kNonBreakingHyphen = 0x2011;

bool isIn(uint32_t codePoint, uint32_t first, uint32_t last) {
    return codePoint - first <= last - first;
}

// Returns true if the character is shown as nothing. The Hangul fillers have the property too, but they stand for a
// jamo that is missing from a syllable, and fonts give them glyphs with a width.
bool isIgnorable(uint32_t codePoint, PrUnicodeFlags flags) {
    if ((flags & PrUnicodeFlag_DefaultIgnorable) == 0)
        return false;
    return codePoint != 0x115f && codePoint != 0x1160 && codePoint != 0x3164 && codePoint != 0xffa0;
}

OtTraits traitsOf(uint32_t codePoint, uint16_t glyph) {
    PrUnicodeFlags flags = prUnicodeFlags(codePoint);
    PrUnicodeGeneralCategory category = prUnicodeGeneralCategory(codePoint);
    OtTraits traits = OtTrait_Known;
    if (isIgnorable(codePoint, flags)) {
        traits |= OtTrait_Ignorable;
        // The Mongolian variation selectors, the tag characters of emoji sequences and the combining grapheme joiner.
        if (isIn(codePoint, 0x180b, 0x180d) || codePoint == 0x180f || isIn(codePoint, 0xe0020, 0xe007f) || codePoint == 0x34f)
            traits |= OtTrait_Hidden;
        if (codePoint == 0x200c)
            traits |= OtTrait_ZeroWidthNonJoiner;
        if (codePoint == 0x200d)
            traits |= OtTrait_ZeroWidthJoiner;
    }
    if ((flags & PrUnicodeFlag_Mark) != 0)
        traits |= OtTrait_Mark | OtTrait_Normalizes;
    if (category == PrUnicodeGeneralCategory_NonspacingMark)
        traits |= OtTrait_NonspacingMark;
    if (category <= PrUnicodeGeneralCategory_OtherLetter)
        traits |= OtTrait_Letter;
    if (category == PrUnicodeGeneralCategory_DecimalNumber)
        traits |= OtTrait_Digit;
    if ((flags & PrUnicodeFlag_VariationSelector) != 0)
        traits |= OtTrait_VariationSelector;
    if (isIn(codePoint, 0x1f1e6, 0x1f1ff))
        traits |= OtTrait_RegionalIndicator;
    if (codePoint == 0x2044)
        traits |= OtTrait_FractionSlash;
    if ((flags & PrUnicodeFlag_CanonicalDecomposition) != 0)
        traits |= OtTrait_Decomposes;
    if (prUnicodeBidiMirror(codePoint) != codePoint)
        traits |= OtTrait_Mirrors;
    if (glyph != 0)
        return traits;
    if ((flags & PrUnicodeFlag_CanonicalDecomposition) != 0)
        traits |= OtTrait_Normalizes;
    // The Ogham space mark is a visible stroke, which a blank does not stand for.
    if (category == PrUnicodeGeneralCategory_SpaceSeparator && codePoint != 0x1680)
        traits |= OtTrait_Normalizes | OtTrait_SpaceFallback;
    return traits;
}

// Returns the type of a lookup of `type` in the numbering of its table.
OtLookupType lookupType(OtLayout layout, uint16_t type) {
    static const OtLookupType kSubstitutions[] = {
        OtLookupType_None, OtLookupType_Single, OtLookupType_Multiple, OtLookupType_Alternate, OtLookupType_Ligature,
        OtLookupType_Context, OtLookupType_ChainedContext, OtLookupType_None, OtLookupType_ReverseChain,
    };
    static const OtLookupType kPositionings[] = {
        OtLookupType_None, OtLookupType_Adjustment, OtLookupType_Pair, OtLookupType_Cursive, OtLookupType_MarkToBase,
        OtLookupType_MarkToLigature, OtLookupType_MarkToMark, OtLookupType_Context, OtLookupType_ChainedContext,
    };
    if (type > 8)
        return OtLookupType_None;
    return layout == OtLayout_Substitution ? kSubstitutions[type] : kPositionings[type];
}

// The type of an extension lookup, whose subtables lead to subtables of another type by 32-bit offsets.
uint16_t extensionType(OtLayout layout) {
    return layout == OtLayout_Substitution ? 7 : 9;
}

// Returns the coverage of the glyphs that a subtable can apply at. Every type starts with it, except a contextual
// subtable of format 3, which has a coverage table for each glyph of its input.
OtTable coverageOf(OtTable table, OtLookupType type, uint16_t format) {
    if (format == 3 && type == OtLookupType_Context)
        return table.uint16At(2) != 0 ? table.follow16(6) : OtTable{};
    if (format == 3 && type == OtLookupType_ChainedContext) {
        uint64_t input = 4 + uint64_t(table.uint16At(2)) * 2;
        return table.uint16At(input) != 0 ? table.follow16(input + 2) : OtTable{};
    }
    return table.follow16(2);
}

void openLayout(const PrFont* font, uint32_t tag, OtLayoutTable* out) {
    OtTable table = otTable(prFontTable(font, tag));
    if (table.uint16At(0) != 1)
        return;
    out->table = table;
    out->scripts = table.follow16(4);
    out->features = table.follow16(6);
    out->lookupList = table.follow16(8);
    if (table.uint16At(2) >= 1)
        out->variations = table.follow32(10);
    uint32_t count = out->lookupList.uint16At(0);
    out->lookups.resizeZeroed(count < kOtMaxLookups ? count : kOtMaxLookups);
}

} // namespace

void otFaceOpen(const PrFont* font, OtFace* out) {
    out->font = font;
    out->unitsPerEm = prFontMetrics(font).unitsPerEm;
    openLayout(font, PR_FONT_TAG('G', 'S', 'U', 'B'), &out->layouts[OtLayout_Substitution]);
    openLayout(font, PR_FONT_TAG('G', 'P', 'O', 'S'), &out->layouts[OtLayout_Positioning]);
    OtTable definitions = otTable(prFontTable(font, PR_FONT_TAG('G', 'D', 'E', 'F')));
    if (definitions.uint16At(0) == 1) {
        out->glyphClasses = definitions.follow16(4);
        out->attachmentClasses = definitions.follow16(10);
        if (definitions.uint16At(2) >= 2)
            out->markSets = definitions.follow16(12);
        if (definitions.uint16At(2) >= 3)
            out->variationStore = definitions.follow32(14);
    }
    aatFaceOpen(font, &out->apple);
}

void otFaceReset(OtFace* face) {
    aatFaceReset(&face->apple);
    auto resetLookup = [](OtLookup& lookup) {
        if (lookup.subtables != nullptr)
            prMemoryFree(lookup.subtables);
        if (lookup.starts != nullptr)
            prMemoryFree(lookup.starts);
    };
    for (OtLookup& lookup : face->arabicLookups)
        resetLookup(lookup);
    face->arabicBytes.reset();
    for (OtLayoutTable& layout : face->layouts) {
        for (OtLookup& lookup : layout.lookups)
            resetLookup(lookup);
        layout.lookups.reset();
        if (layout.unmatched != nullptr)
            prMemoryFree(layout.unmatched);
    }
    for (OtCharacter* page : face->characters) {
        if (page != nullptr)
            prMemoryFree(page);
    }
}

OtCharacter otFaceReadCharacter(OtFace* face, uint32_t codePoint) {
    uint16_t glyph = prFontCodePointGlyph(face->font, codePoint);
    if (glyph == 0 && codePoint == kNonBreakingHyphen)
        glyph = prFontCodePointGlyph(face->font, kHyphen);
    if (codePoint / kOtPageSize >= kOtCharacterPageCount)
        return OtCharacter{glyph, OtTrait_Known};
    OtCharacter*& page = face->characters[codePoint / kOtPageSize];
    if (page == nullptr)
        page = allocZeroedArray<OtCharacter>(kOtPageSize);
    OtCharacter& character = page[codePoint % kOtPageSize];
    character = OtCharacter{glyph, traitsOf(codePoint, glyph)};
    return character;
}

OtGlyphFlags otFaceGlyphFlags(const OtFace* face, uint16_t glyph) {
    switch (otClass(face->glyphClasses, glyph)) {
        case 1:
            return OtGlyphFlag_Base;
        case 2:
            return OtGlyphFlag_Ligature;
        case 3:
            return OtGlyphFlags(OtGlyphFlag_Mark | otClass(face->attachmentClasses, glyph) << 8);
        default:
            return 0;
    }
}

OtLookup* PR_NULLABLE otFaceLookup(OtFace* face, OtLayout layout, uint32_t index) {
    RawArray<OtLookup>& lookups = face->layouts[layout].lookups;
    if (index >= lookups.count)
        return nullptr;
    OtLookup* lookup = &lookups.data[index];
    if (!lookup->isRead) {
        OtTable table = face->layouts[layout].lookupList.follow16(2 + uint64_t(index) * 2);
        otFaceReadLookup(face, layout, table, uint16_t(index + 1), lookup);
    }
    return lookup;
}

void otFaceReadLookup(OtFace* face, OtLayout layout, OtTable table, uint16_t number, OtLookup* out) {
    out->isRead = true;
    out->number = number;
    uint16_t type = table.uint16At(0);
    uint16_t count = table.uint16At(4);
    out->flags = table.uint16At(2);
    if (table.size < 6 || (table.size - 6) / 2 < count)
        return;
    if ((out->flags & OtLookupFlag_MarkFilteringSet) != 0) {
        uint16_t set = table.uint16At(6 + uint64_t(count) * 2);
        if (face->markSets.uint16At(0) == 1 && set < face->markSets.uint16At(2))
            out->markSet = face->markSets.follow32(4 + uint64_t(set) * 4);
    }
    out->subtables = allocZeroedArray<OtSubtable>(count != 0 ? count : 1);
    uint32_t startCount = kOtMinStarts;
    while (startCount < count * 2u && startCount < kOtMaxStarts)
        startCount *= 2;
    out->starts = allocZeroedArray<OtLookupStart>(startCount);
    out->startMask = startCount - 1;
    out->isKerning = true;
    for (uint16_t i = 0; i < count; ++i) {
        OtTable subtable = table.follow16(6 + uint64_t(i) * 2);
        uint16_t subtableType = type;
        if (type == extensionType(layout)) {
            subtableType = subtable.uint16At(2);
            subtable = subtable.uint16At(0) == 1 ? subtable.follow32(4) : OtTable{};
        }
        OtSubtable& s = out->subtables[out->subtableCount];
        s.type = lookupType(layout, subtableType);
        s.format = subtable.uint16At(0);
        if (subtable.size == 0 || s.type == OtLookupType_None)
            continue;
        // Every subtable of a lookup has the lookup's type.
        if (out->subtableCount != 0 && s.type != out->type)
            continue;
        out->type = s.type;
        s.table = subtable;
        s.coverage = coverageOf(subtable, s.type, s.format);
        ++out->subtableCount;
        OtValueFormat horizontal = OtValueFormat_XPlacement | OtValueFormat_XAdvance | OtValueFormat_XPlacementDevice |
            OtValueFormat_XAdvanceDevice;
        if (s.type != OtLookupType_Pair || (subtable.uint16At(4) & ~horizontal) != 0 || subtable.uint16At(6) != 0)
            out->isKerning = false;
    }
    if (otMatchesNeighbours(out->type) && face->layouts[layout].unmatched == nullptr)
        face->layouts[layout].unmatched = allocZeroedArray<uint64_t>(kOtUnmatchedCount);
}

bool otLookupCovers(const OtLookup* lookup, uint16_t glyph) {
    for (uint32_t i = 0; i < lookup->subtableCount; ++i) {
        if (otCovers(lookup->subtables[i].coverage, glyph))
            return true;
    }
    return false;
}

OtLookupStart otLookupFindStart(const OtLookup* lookup, uint16_t glyph, uint32_t firstSubtable) {
    OtLookupStart start{.key = otStartKey(glyph, firstSubtable), .subtable = lookup->subtableCount};
    for (uint32_t i = firstSubtable; i < lookup->subtableCount; ++i) {
        uint32_t index = otCoverageIndex(lookup->subtables[i].coverage, glyph);
        if (index == kOtCoverageMissing)
            continue;
        start.subtable = uint16_t(i);
        start.index = uint16_t(index);
        break;
    }
    return start;
}

} // namespace pr_impl
