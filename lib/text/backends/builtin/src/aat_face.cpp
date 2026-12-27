// Reading Apple's layout tables.

#include "text/backends/builtin/src/aat_face.h"

#include "pr/search.h"

namespace pr_impl {

namespace {

// Returns true for a morx table that a font has by mistake. AALMAGHRIBI.ttf, a font for Arabic that Windows shipped,
// has one that breaks its text, beside a GSUB that is right. The lengths of its tables tell it.
bool isMistaken(const PrFont* font, OtTable morphs) {
    return morphs.size == 19892 && prFontTable(font, PR_FONT_TAG('G', 'S', 'U', 'B')).size == 2794 &&
        prFontTable(font, PR_FONT_TAG('G', 'D', 'E', 'F')).size == 340;
}

// Reads a subtable of a chain. Returns false for one of a kind that is not known.
bool readMorph(OtTable table, bool isExtended, uint32_t glyphCount, AatMorph* out) {
    uint32_t coverage = isExtended ? table.uint32At(4) : uint32_t(table.uint16At(2)) << 16 | table.uint16At(2);
    out->kind = AatMorphKind(coverage & (isExtended ? 0xff : 7));
    out->isExtended = isExtended;
    out->isVertical = (coverage & 0x80000000) != 0;
    out->isBackward = (coverage & 0x40000000) != 0;
    out->isAnyDirection = (coverage & 0x20000000) != 0;
    out->isLogical = (coverage & 0x10000000) != 0;
    out->flags = table.uint32At(isExtended ? 8 : 4);
    out->table = table.from(isExtended ? 12 : 8);
    switch (out->kind) {
        case AatMorphKind_Rearrange:
            return aatMachineOpen(out->table, isExtended, 0, glyphCount, &out->machine);
        case AatMorphKind_Contextual:
        case AatMorphKind_Insert:
            return aatMachineOpen(out->table, isExtended, 2, glyphCount, &out->machine);
        case AatMorphKind_Ligature:
            return aatMachineOpen(out->table, isExtended, isExtended ? 1 : 0, glyphCount, &out->machine);
        case AatMorphKind_Replace:
            return true;
        default:
            return false;
    }
}

void readMorphs(OtTable table, bool isExtended, AatFace* out) {
    uint32_t chainCount = table.uint32At(4);
    uint64_t at = 8;
    for (uint32_t i = 0; i < chainCount && at < table.size; ++i) {
        OtTable chain = table.from(at);
        uint32_t featureCount = isExtended ? chain.uint32At(8) : chain.uint16At(8);
        uint32_t subtableCount = isExtended ? chain.uint32At(12) : chain.uint16At(10);
        uint32_t header = isExtended ? 16 : 12;
        out->chains.push(AatChain{
            .features = chain.from(header),
            .featureCount = chain.recordsAt(header, featureCount, 12),
            .defaultFlags = chain.uint32At(0),
        });
        uint64_t subtableAt = header + uint64_t(featureCount) * 12;
        for (uint32_t k = 0; k < subtableCount && subtableAt < chain.size; ++k) {
            OtTable subtable = chain.from(subtableAt);
            uint32_t length = isExtended ? subtable.uint32At(0) : subtable.uint16At(0);
            AatMorph morph{.chain = i};
            if (readMorph(subtable, isExtended, out->glyphCount, &morph))
                out->morphs.push(morph);
            if (length < (isExtended ? 12u : 8u))
                break;
            subtableAt += length;
        }
        uint32_t length = chain.uint32At(4);
        if (length < header)
            break;
        at += length;
    }
}

// Reads the subtables of kerx, or of either version of kern: Apple's has wider fields than the one of OpenType, and
// reversed senses of its flags.
void readKerns(OtTable table, bool isExtended, uint32_t glyphCount, RawArray<AatKern>* out) {
    bool isWide = isExtended || table.uint16At(0) == 1;
    uint32_t count = isWide ? table.uint32At(4) : table.uint16At(2);
    uint64_t at = isWide ? 8 : 4;
    for (uint32_t i = 0; i < count && at < table.size; ++i) {
        OtTable subtable = table.from(at);
        AatKern kern{.table = subtable, .isExtended = isExtended};
        uint32_t length = isWide ? subtable.uint32At(0) : subtable.uint16At(2);
        bool isUsed = true;
        // The last may be longer than it says.
        if (i + 1 < count && length < subtable.size)
            kern.table.size = length;
        uint32_t coverage = isExtended ? subtable.uint32At(4) : subtable.uint16At(4);
        if (isExtended) {
            kern.headerSize = 12;
            kern.kind = AatKernKind(coverage & 0xff);
            kern.isVertical = (coverage & 0x80000000) != 0;
            kern.isCrossStream = (coverage & 0x40000000) != 0;
            kern.isBackward = (coverage & 0x10000000) != 0;
            kern.tupleCount = subtable.uint32At(8);
        } else if (isWide) {
            kern.headerSize = 8;
            kern.kind = AatKernKind(coverage & 0xff);
            kern.isVertical = (coverage & 0x8000) != 0;
            kern.isCrossStream = (coverage & 0x4000) != 0;
            // The adjustments of a variation of the font, which kerning without them is closest to.
            isUsed = (coverage & 0x2000) == 0;
        } else {
            kern.headerSize = 6;
            kern.kind = AatKernKind(coverage >> 8);
            kern.isVertical = (coverage & 1) == 0;
            kern.isCrossStream = (coverage & 4) != 0;
            // The least that the glyphs may be apart, rather than an adjustment.
            isUsed = (coverage & 2) == 0;
        }
        OtTable body = kern.table.from(kern.headerSize);
        if (kern.kind == AatKernKind_Machine)
            isUsed = isUsed && aatMachineOpen(body, isExtended, isExtended ? 1 : 0, glyphCount, &kern.machine);
        else if (kern.kind == AatKernKind_Attach)
            isUsed = isUsed && isExtended && aatMachineOpen(body, true, 1, glyphCount, &kern.machine);
        else if (kern.kind == AatKernKind_ByteClasses)
            isUsed = isUsed && !isExtended;
        else if (kern.kind == AatKernKind_Lookups)
            isUsed = isUsed && isExtended;
        else
            isUsed = isUsed && (kern.kind == AatKernKind_Pairs || kern.kind == AatKernKind_Classes);
        if (isUsed)
            out->push(kern);
        // The length in the version of OpenType is 16 bits, too few for some fonts, whose one subtable runs to the end.
        if (length <= kern.headerSize || (!isWide && count == 1))
            break;
        at += length;
    }
}

// Returns the kerning that a subtable gives as `value`. In a font with variations, that is the offset into `values` of
// one for each instance, of which the first is the default.
int32_t tupleValue(const AatKern& kern, OtTable values, int32_t value) {
    return kern.tupleCount != 0 ? values.int16At(uint32_t(value)) : value;
}

} // namespace

void aatFaceOpen(const PrFont* font, AatFace* out) {
    out->glyphCount = prFontGlyphCount(font);
    OtTable morx = otTable(prFontTable(font, PR_FONT_TAG('m', 'o', 'r', 'x')));
    OtTable mort = otTable(prFontTable(font, PR_FONT_TAG('m', 'o', 'r', 't')));
    bool isExtended = morx.uint16At(0) != 0;
    OtTable morphs = isExtended ? morx : mort;
    out->hasMorphs = (isExtended || mort.uint32At(0) != 0) && !isMistaken(font, morphs);
    if (out->hasMorphs)
        readMorphs(morphs, isExtended, out);
    OtTable kerx = otTable(prFontTable(font, PR_FONT_TAG('k', 'e', 'r', 'x')));
    out->hasKerx = kerx.uint16At(0) != 0;
    if (out->hasKerx)
        readKerns(kerx, true, out->glyphCount, &out->kerx);
    OtTable kern = otTable(prFontTable(font, PR_FONT_TAG('k', 'e', 'r', 'n')));
    if (kern.uint16At(0) <= 1)
        readKerns(kern, false, out->glyphCount, &out->kern);
    out->anchors = otTable(prFontTable(font, PR_FONT_TAG('a', 'n', 'k', 'r')));
    out->features = otTable(prFontTable(font, PR_FONT_TAG('f', 'e', 'a', 't')));
    out->languages = otTable(prFontTable(font, PR_FONT_TAG('l', 't', 'a', 'g')));
    // Fonts from before variations have a trak table that Core Text does not apply. The STAT table tells them apart.
    if (prFontTable(font, PR_FONT_TAG('S', 'T', 'A', 'T')).size != 0)
        out->tracking = otTable(prFontTable(font, PR_FONT_TAG('t', 'r', 'a', 'k')));
}

void aatFaceReset(AatFace* face) {
    for (AatMorph& morph : face->morphs)
        aatMachineReset(&morph.machine);
    for (AatKern& kern : face->kerx)
        aatMachineReset(&kern.machine);
    for (AatKern& kern : face->kern)
        aatMachineReset(&kern.machine);
    face->chains.reset();
    face->morphs.reset();
    face->kerx.reset();
    face->kern.reset();
}

bool aatMorphStartsAt(const AatFace* face, const AatMorph& morph, uint16_t glyph) {
    if (morph.kind == AatMorphKind_Replace)
        return aatLookup(morph.table, glyph, face->glyphCount, 2) != kAatMissing;
    return aatMachineStartsAt(&morph.machine, glyph);
}

bool aatKernStartsAt(const AatKern& kern, uint16_t glyph) {
    return aatKernIsOfPairs(kern) || aatMachineStartsAt(&kern.machine, glyph);
}

int32_t aatKernPair(const AatFace* face, const AatKern& kern, uint16_t left, uint16_t right) {
    OtTable table = kern.table;
    uint32_t start = kern.headerSize;
    if (kern.kind == AatKernKind_Pairs) {
        // Pairs of glyphs with a value each, sorted by pair.
        uint32_t key = uint32_t(left) << 16 | right;
        uint32_t listed = kern.isExtended ? table.uint32At(start) : table.uint16At(start);
        uint64_t pairs = start + (kern.isExtended ? 16 : 8);
        uint32_t count = table.recordsAt(pairs, listed, 6);
        uint32_t at = partitionPoint(0, count, [&](uint32_t i) { return table.uint32At(pairs + uint64_t(i) * 6) < key; });
        uint64_t pair = pairs + uint64_t(at) * 6;
        return at != count && table.uint32At(pair) == key ? tupleValue(kern, table, table.int16At(pair + 4)) : 0;
    }
    if (kern.kind == AatKernKind_Classes && kern.isExtended) {
        uint32_t row = aatLookup(table.follow32(start + 4), left, face->glyphCount, 2);
        uint32_t column = aatLookup(table.follow32(start + 8), right, face->glyphCount, 2);
        // The classes are byte offsets, of a row and into it. HarfBuzz has them as indices, but Core Text does not.
        uint64_t offset = uint64_t(row != kAatMissing ? row : 0) + (column != kAatMissing ? column : 0);
        return tupleValue(kern, table, table.follow32(start + 12).int16At(offset));
    }
    if (kern.kind == AatKernKind_Classes) {
        // A left class is the byte offset of its row from the subtable, and a right class that of its column in a row.
        uint32_t row = aatClassTableValue(table.follow16(start + 2), left, 2);
        uint32_t column = aatClassTableValue(table.follow16(start + 4), right, 2);
        uint32_t at = (row != kAatMissing ? row : 0) + (column != kAatMissing ? column : 0);
        return at >= table.uint16At(start + 6) ? table.int16At(at) : 0;
    }
    if (kern.kind == AatKernKind_ByteClasses) {
        uint32_t glyphCount = table.uint16At(start);
        uint32_t valueCount = table.uint8At(start + 2);
        uint32_t rowCount = table.uint8At(start + 3);
        uint32_t columnCount = table.uint8At(start + 4);
        uint64_t values = start + 6;
        uint64_t rows = values + valueCount * 2;
        uint64_t columns = rows + glyphCount;
        if (left >= glyphCount || right >= glyphCount)
            return 0;
        uint32_t row = table.uint8At(rows + left);
        uint32_t column = table.uint8At(columns + right);
        uint32_t index = table.uint8At(columns + glyphCount + uint64_t(row) * columnCount + column);
        return row < rowCount && column < columnCount && index < valueCount ? table.int16At(values + index * 2) : 0;
    }
    // The lookups of the two glyphs, whose sum is the index of their value.
    uint32_t valueSize = (table.uint32At(start) & 1) != 0 ? 4 : 2;
    uint32_t row = aatLookup(table.follow32(start + 8), left, face->glyphCount, valueSize);
    uint32_t column = aatLookup(table.follow32(start + 12), right, face->glyphCount, valueSize);
    uint64_t index = uint64_t(row != kAatMissing ? row : 0) + (column != kAatMissing ? column : 0);
    OtTable values = table.follow32(start + 16);
    int32_t value = valueSize == 4 ? int32_t(values.uint32At(index * 4)) : values.int16At(index * 2);
    return tupleValue(kern, table.follow32(start + 20), value);
}

} // namespace pr_impl
