// A bare CFF font as an sfnt: the CFF table as it is, beside the tables that an sfnt of CFF outlines needs, derived
// from it.

#include "font/src/cff_sfnt.h"

#include "pr/float.h"
#include "pr/font.h"
#include "pr/font_glyph_name.h"

#include "font/src/cff.h"
#include "font/src/font_write.h"

namespace pr_impl {

namespace {

constexpr uint32_t kOtto = PR_FONT_TAG('O', 'T', 'T', 'O');

// Appends a name record's string as UTF-16BE, from its ASCII: a CFF name is printable ASCII.
void putUtf16(RawArray<uint8_t>& out, PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        uint8_t c = uint8_t(text.data[i]);
        fontPut16(out, c >= 0x20 && c < 0x7f ? c : '?');
    }
}

// The name table: the family (1), the subfamily (2), the full name (4) and the PostScript name (6), each for the
// Windows platform in Unicode, US English.
RawArray<uint8_t> nameTable(PrStringView name) {
    PrStringView strings[4] = {name, "Regular", name, name};
    uint16_t ids[4] = {1, 2, 4, 6};
    RawArray<uint8_t> out;
    fontPut16(out, 0);
    fontPut16(out, 4);
    fontPut16(out, 6 + 4 * 12);
    uint32_t offset = 0;
    for (uint32_t i = 0; i < 4; ++i) {
        uint32_t length = uint32_t(strings[i].size) * 2;
        fontPut16(out, 3);
        fontPut16(out, 1);
        fontPut16(out, 0x409);
        fontPut16(out, ids[i]);
        fontPut16(out, length);
        fontPut16(out, offset);
        offset += length;
    }
    for (uint32_t i = 0; i < 4; ++i)
        putUtf16(out, strings[i]);
    return out;
}

// A mapping of a code point to a glyph.
struct CodePointGlyph {
    uint32_t codePoint;
    uint32_t glyph;
};

// The cmap table: a Unicode subtable of format 12 (3, 10) that maps each code point to the first glyph whose name
// stands for that code point alone. A CIDFont's glyphs have no names, and it has a cmap of no groups.
RawArray<uint8_t> cmapTable(const CffFace& face) {
    RawArray<CodePointGlyph> pairs;
    for (uint32_t glyph = 1; glyph < cffGlyphCount(face); ++glyph) {
        uint32_t codePoint = 0;
        PrStringView name = cffGlyphName(face, glyph);
        if (name.size != 0 && prFontGlyphNameCodePoints(name, PrFontGlyphNames_Agl, &codePoint, 1) == 1)
            pairs.push(CodePointGlyph{codePoint, glyph});
    }
    // Sorted by code point, and by glyph within one, keeping the first glyph of each code point.
    for (uint32_t i = 1; i < pairs.count; ++i) {
        CodePointGlyph item = pairs.data[i];
        uint32_t k = i;
        for (; k > 0 && (pairs.data[k - 1].codePoint > item.codePoint ||
                (pairs.data[k - 1].codePoint == item.codePoint && pairs.data[k - 1].glyph > item.glyph)); --k)
            pairs.data[k] = pairs.data[k - 1];
        pairs.data[k] = item;
    }
    RawArray<CodePointGlyph> unique;
    for (uint32_t i = 0; i < pairs.count; ++i) {
        if (unique.count == 0 || unique.data[unique.count - 1].codePoint != pairs.data[i].codePoint)
            unique.push(pairs.data[i]);
    }
    pairs.reset();
    RawArray<uint8_t> out;
    fontPut16(out, 0);
    fontPut16(out, 1);
    fontPut16(out, 3);
    fontPut16(out, 10);
    fontPut32(out, 12);
    fontPut16(out, 12);
    fontPut16(out, 0);
    fontPut32(out, 16 + unique.count * 12);
    fontPut32(out, 0);
    fontPut32(out, unique.count);
    for (uint32_t i = 0; i < unique.count; ++i) {
        fontPut32(out, unique.data[i].codePoint);
        fontPut32(out, unique.data[i].codePoint);
        fontPut32(out, unique.data[i].glyph);
    }
    unique.reset();
    return out;
}

int16_t clampShort(float value) {
    float rounded = prF32Round(value);
    return int16_t(rounded < -32768 ? -32768 : rounded > 32767 ? 32767 : rounded);
}

} // namespace

bool fontIsCff(PrByteView bytes) {
    // Major version 1, a header of at least four bytes, and an offset size of 1 through 4.
    return bytes.size >= 4 && bytes.data[0] == 1 && bytes.data[2] >= 4 && bytes.data[3] >= 1 && bytes.data[3] <= 4;
}

bool fontSfntFromCff(PrByteView bytes, PrByteView cmap, RawArray<uint8_t>& out) {
    if (!fontIsCff(bytes) || bytes.size > 0xffffffffu)
        return false;
    CffFace face{};
    if (!cffOpenTable(SfntTable{bytes.data, uint32_t(bytes.size)}, false, &face)) {
        cffReset(face);
        return false;
    }
    uint32_t glyphCount = cffGlyphCount(face);
    if (glyphCount > 0xffff) {
        cffReset(face);
        return false;
    }
    // The em is the inverse of the FontMatrix's scale; a font's units are a whole fraction of its em.
    PrAffine2 matrix = cffGlyphMatrix(face, glyphCount > 1 ? 1 : 0);
    float scale = prF32Abs(matrix.a);
    float em = scale > 0 ? prF32Round(1 / scale) : 1000;
    uint32_t unitsPerEm = em < 16 ? 16 : em > 16384 ? 16384 : uint32_t(em);
    float toUnits = scale > 0 ? float(unitsPerEm) * scale : 1;

    RawArray<FontWriteTable> tables;
    RawArray<uint8_t> cff;
    cff.append(bytes.data, uint32_t(bytes.size));
    tables.push(FontWriteTable{PR_FONT_TAG('C', 'F', 'F', ' '), cff});

    PrRect box = face.fontBBox;
    int16_t xMin = clampShort(box.left * toUnits);
    int16_t yMin = clampShort(box.top * toUnits);
    int16_t xMax = clampShort(box.right * toUnits);
    int16_t yMax = clampShort(box.bottom * toUnits);

    RawArray<uint8_t> hmtx;
    float widest = 0;
    for (uint32_t glyph = 0; glyph < glyphCount; ++glyph) {
        float width = cffGlyphWidth(face, glyph) * toUnits;
        width = width < 0 ? 0 : width > 65535 ? 65535 : width;
        widest = width > widest ? width : widest;
        fontPut16(hmtx, uint32_t(prF32Round(width)));
        fontPut16(hmtx, 0);
    }
    tables.push(FontWriteTable{PR_FONT_TAG('h', 'm', 't', 'x'), hmtx});

    RawArray<uint8_t> head;
    fontPut32(head, 0x00010000);
    fontPut32(head, 0x00010000);
    fontPut32(head, 0);                     // checksum adjustment, which the writer fills in
    fontPut32(head, 0x5f0f3cf5);
    fontPut16(head, 0x0003);                // baseline at y = 0, left sidebearing at x = 0
    fontPut16(head, unitsPerEm);
    for (uint32_t i = 0; i < 4; ++i)
        fontPut32(head, 0);                 // created and modified
    fontPut16(head, uint32_t(uint16_t(xMin)));
    fontPut16(head, uint32_t(uint16_t(yMin)));
    fontPut16(head, uint32_t(uint16_t(xMax)));
    fontPut16(head, uint32_t(uint16_t(yMax)));
    fontPut16(head, 0);                     // macStyle
    fontPut16(head, 8);                     // lowestRecPPEM
    fontPut16(head, 2);                     // fontDirectionHint
    fontPut16(head, 0);                     // indexToLocFormat
    fontPut16(head, 0);                     // glyphDataFormat
    tables.push(FontWriteTable{PR_FONT_TAG('h', 'e', 'a', 'd'), head});

    RawArray<uint8_t> hhea;
    fontPut32(hhea, 0x00010000);
    fontPut16(hhea, uint32_t(uint16_t(yMax)));
    fontPut16(hhea, uint32_t(uint16_t(yMin)));
    fontPut16(hhea, 0);                     // lineGap
    fontPut16(hhea, uint32_t(prF32Round(widest)));
    fontPut16(hhea, uint32_t(uint16_t(xMin)));
    fontPut16(hhea, 0);                     // minRightSideBearing
    fontPut16(hhea, uint32_t(uint16_t(xMax)));
    fontPut16(hhea, 1);                     // caretSlopeRise
    fontPut16(hhea, 0);                     // caretSlopeRun
    for (uint32_t i = 0; i < 5; ++i)
        fontPut16(hhea, 0);                 // caretOffset and reserved
    fontPut16(hhea, 0);                     // metricDataFormat
    fontPut16(hhea, glyphCount);
    tables.push(FontWriteTable{PR_FONT_TAG('h', 'h', 'e', 'a'), hhea});

    RawArray<uint8_t> maxp;
    fontPut32(maxp, 0x00005000);
    fontPut16(maxp, glyphCount);
    tables.push(FontWriteTable{PR_FONT_TAG('m', 'a', 'x', 'p'), maxp});

    RawArray<uint8_t> post;
    fontPut32(post, 0x00030000);
    for (uint32_t i = 0; i < 7; ++i)
        fontPut32(post, 0);
    tables.push(FontWriteTable{PR_FONT_TAG('p', 'o', 's', 't'), post});

    PrStringView name{reinterpret_cast<const char*>(face.name.data), face.name.size};
    tables.push(FontWriteTable{PR_FONT_TAG('n', 'a', 'm', 'e'), nameTable(name)});
    RawArray<uint8_t> cmapBytes;
    if (cmap.size != 0)
        cmapBytes.append(cmap.data, uint32_t(cmap.size));
    else
        cmapBytes = cmapTable(face);
    tables.push(FontWriteTable{PR_FONT_TAG('c', 'm', 'a', 'p'), cmapBytes});

    fontWriteSfnt(tables, kOtto, out);
    tables.reset();
    cffReset(face);
    return true;
}

} // namespace pr_impl
