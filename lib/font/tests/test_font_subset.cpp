#include "pr/array.h"
#include "pr/blob_ref.h"
#include "pr/float.h"
#include "pr/font_subset.h"
#include "pr/path.h"
#include "pr/string.h"

#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

extern "C" int prTestFontSubsetCApi(void);

namespace pr_impl {

using namespace harness;
using namespace pr;

namespace {

void collect(void* PR_NULLABLE context, PrByteView bytes) {
    Array<uint8_t>& out = *static_cast<Array<uint8_t>*>(context);
    out.append(bytes.data, uint32_t(bytes.size));
}

const PrFont* open(const char* path) {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(path), 0, nullptr, &font) == PrStatus_Ok);
    return font;
}

// Returns the glyph's outline as text, each coordinate with six decimals.
String outline(const PrFont* font, uint16_t glyph) {
    PrPath* path = prPathCreate();
    String text;
    if (prFontGlyphOutline(font, glyph, 0, prAffine2Identity(), path)) {
        const PrVec2* points = prPathPoints(path);
        for (uint32_t i = 0; i < prPathPointCount(path); ++i)
            formatTo(text, "{:.6f},{:.6f} ", points[i].x, points[i].y);
    }
    prPathDestroy(path);
    return text;
}

uint32_t read32(const Array<uint8_t>& b, uint32_t at) {
    return uint32_t(b[at]) << 24 | uint32_t(b[at + 1]) << 16 | uint32_t(b[at + 2]) << 8 | b[at + 3];
}

void write32(Array<uint8_t>& b, uint32_t at, uint32_t value) {
    for (uint32_t k = 0; k < 4; ++k)
        b[at + k] = uint8_t(value >> (24 - k * 8));
}

// Returns the font file `file` with its CFF table replaced by `cff`, so that a bare CFF subset opens as a font.
Array<uint8_t> withCff(const Array<uint8_t>& file, const Array<uint8_t>& cff) {
    uint32_t count = uint32_t(file[4]) << 8 | file[5];
    Array<uint8_t> out;
    out.append(file.data(), 12 + count * 16);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t record = 12 + i * 16;
        uint32_t tag = read32(file, record);
        uint32_t offset = read32(file, record + 8);
        uint32_t length = read32(file, record + 12);
        write32(out, record + 8, out.count());
        if (tag == PR_FONT_TAG('C', 'F', 'F', ' ')) {
            write32(out, record + 12, cff.count());
            out.append(cff.span());
        } else {
            out.append(file.data() + offset, length);
        }
        while (out.count() % 4 != 0)
            out.push(0);
    }
    return out;
}

// Returns the CFF table of the font file `file`.
Array<uint8_t> cffTable(const Array<uint8_t>& file) {
    uint32_t count = uint32_t(file[4]) << 8 | file[5];
    Array<uint8_t> out;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t record = 12 + i * 16;
        if (read32(file, record) == PR_FONT_TAG('C', 'F', 'F', ' '))
            out.append(file.data() + read32(file, record + 8), read32(file, record + 12));
    }
    return out;
}

uint32_t readBig(const Array<uint8_t>& b, uint32_t at, uint32_t size) {
    uint32_t value = 0;
    for (uint32_t k = 0; k < size; ++k)
        value = value << 8 | b[at + k];
    return value;
}

// Returns where the INDEX at `at` of the CFF table `cff` ends, and the start and end of its first item.
uint32_t cffIndex(const Array<uint8_t>& cff, uint32_t at, uint32_t* first, uint32_t* firstEnd) {
    uint32_t count = readBig(cff, at, 2);
    if (count == 0)
        return at + 2;
    uint32_t offSize = cff[at + 2];
    uint32_t data = at + 3 + (count + 1) * offSize - 1;
    *first = data + readBig(cff, at + 3, offSize);
    *firstEnd = data + readBig(cff, at + 3 + offSize, offSize);
    return data + readBig(cff, at + 3 + count * offSize, offSize);
}

// The operators of the Top DICT that the test reads: the ROS, which makes a font CID-keyed, and the CID count.
constexpr uint32_t kCffRos = 1230;
constexpr uint32_t kCffCidCount = 1234;
constexpr uint32_t kCffCharset = 15;

// Returns the first integer operand of `op` in the Top DICT of the CFF table `cff`, or -1 if the DICT has no `op`.
int64_t cffTopOperand(const Array<uint8_t>& cff, uint32_t op) {
    uint32_t start = 0;
    uint32_t end = 0;
    uint32_t names = cffIndex(cff, cff[2], &start, &end);
    cffIndex(cff, names, &start, &end);
    int64_t operands[48];
    uint32_t count = 0;
    for (uint32_t at = start; at < end;) {
        uint8_t b0 = cff[at];
        int64_t value = 0;
        if (b0 <= 21) {
            uint32_t found = b0 == 12 ? 1200 + cff[at + 1] : b0;
            at += b0 == 12 ? 2 : 1;
            if (found == op)
                return count != 0 ? operands[0] : -1;
            count = 0;
            continue;
        }
        if (b0 == 28) {
            value = int16_t(readBig(cff, at + 1, 2));
            at += 3;
        } else if (b0 == 29) {
            value = int32_t(readBig(cff, at + 1, 4));
            at += 5;
        } else if (b0 == 30) {
            // A real, whose nibbles end at 0xf.
            for (++at; (cff[at] & 0xf) != 0xf && (cff[at] >> 4) != 0xf; ++at) {}
            ++at;
        } else if (b0 <= 246) {
            value = int64_t(b0) - 139;
            at += 1;
        } else if (b0 <= 250) {
            value = (int64_t(b0) - 247) * 256 + cff[at + 1] + 108;
            at += 2;
        } else {
            value = -(int64_t(b0) - 251) * 256 - cff[at + 1] - 108;
            at += 2;
        }
        if (count < 48)
            operands[count++] = value;
    }
    return -1;
}

// Returns the CID that the charset of the CID-keyed CFF table `cff` gives `glyph`.
uint32_t charsetCid(const Array<uint8_t>& cff, uint32_t glyph) {
    if (glyph == 0)
        return 0;
    uint32_t at = uint32_t(cffTopOperand(cff, kCffCharset));
    uint8_t format = cff[at++];
    if (format == 0)
        return readBig(cff, at + (glyph - 1) * 2, 2);
    uint32_t g = 1;
    uint32_t countSize = format == 1 ? 1 : 2;
    for (;;) {
        uint32_t first = readBig(cff, at, 2);
        uint32_t left = readBig(cff, at + 2, countSize);
        if (glyph <= g + left)
            return first + (glyph - g);
        g += left + 1;
        at += 2 + countSize;
    }
}

// Returns the font file `file` with the glyph count of its maxp table set to `count`.
Array<uint8_t> withGlyphCount(Array<uint8_t> file, uint32_t count) {
    uint32_t tables = uint32_t(file[4]) << 8 | file[5];
    for (uint32_t i = 0; i < tables; ++i) {
        uint32_t record = 12 + i * 16;
        if (read32(file, record) == PR_FONT_TAG('m', 'a', 'x', 'p')) {
            uint32_t at = read32(file, record + 8) + 4;
            file[at] = uint8_t(count >> 8);
            file[at + 1] = uint8_t(count);
        }
    }
    return file;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the subset header compiles as C") {
    CHECK(prTestFontSubsetCApi() == 0);
}

TEST_CASE("a TrueType subset keeps the glyphs asked for under their ids") {
    const PrFont* font = open(PR_FONTS_DIR "/NotoSans[wdth,wght].ttf");
    CHECK(prFontSubsetFormat(font) == PrFontSubsetFormat_TrueType);
    uint16_t a = prFontCodePointGlyph(font, 'a');
    uint16_t e = prFontCodePointGlyph(font, 'e');
    uint16_t aacute = prFontCodePointGlyph(font, 0xe1);
    uint16_t glyphs[2] = {e, aacute};
    Array<uint8_t> bytes;
    CHECK(prFontSubset(font, glyphs, 2, collect, &bytes) == PrFontSubsetFormat_TrueType);
    CHECK(bytes.count() < prFontData(font).size / 10);
    const PrFont* subset = nullptr;
    REQUIRE(prFontCreate(BlobRef::adopt(prBlobCopy(bytes)), 0, nullptr, &subset) == PrStatus_Ok);
    uint16_t largest = e > aacute ? e : aacute;
    CHECK(prFontGlyphCount(subset) >= uint32_t(largest) + 1);
    CHECK(outline(subset, e) == outline(font, e));
    CHECK(outline(subset, aacute) == outline(font, aacute));
    CHECK(prFontGlyphAdvance(subset, e, 0) == prFontGlyphAdvance(font, e, 0));
    // A glyph that no kept glyph is built from is empty, unless the accent is built from it.
    if (a < largest && outline(subset, a) != "")
        CHECK(outline(subset, a) == outline(font, a));
    uint16_t z = prFontCodePointGlyph(font, 'z');
    if (z < largest)
        CHECK(outline(subset, z) == "");
    prFontRelease(subset);
    prFontRelease(font);
}

TEST_CASE("a CFF subset keeps the glyphs asked for under their ids") {
    const PrFont* font = open(PR_FONTS_DIR "/SFNT-CFF-Reference.otf");
    CHECK(prFontSubsetFormat(font) == PrFontSubsetFormat_Cff);
    uint32_t count = prFontGlyphCount(font);
    REQUIRE(count > 3);
    uint16_t kept = uint16_t(count - 2);
    Array<uint8_t> cff;
    CHECK(prFontSubset(font, &kept, 1, collect, &cff) == PrFontSubsetFormat_Cff);
    PrByteView data = prFontData(font);
    Array<uint8_t> file;
    file.append(data.data, uint32_t(data.size));
    Array<uint8_t> rebuilt = withCff(file, cff);
    const PrFont* subset = nullptr;
    REQUIRE(prFontCreate(BlobRef::adopt(prBlobCopy(rebuilt)), 0, nullptr, &subset) == PrStatus_Ok);
    CHECK(outline(subset, kept) == outline(font, kept));
    CHECK(outline(subset, 0) == outline(font, 0));
    for (uint16_t g = 1; g < kept; ++g)
        CHECK(outline(subset, g) == "");
    prFontRelease(subset);
    prFontRelease(font);
}

TEST_CASE("a CID-keyed CFF subset gives each glyph its id as its CID") {
    // The font's charset gives its glyphs CIDs other than their ids, which the subset's must not.
    const PrFont* font = open(PR_FONTS_DIR "/NotoSansCJKkr-Regular-subset.otf");
    CHECK(prFontSubsetFormat(font) == PrFontSubsetFormat_Cff);
    uint16_t glyphs[2] = {prFontCodePointGlyph(font, 0xc548), prFontCodePointGlyph(font, 0xb155)};
    REQUIRE(glyphs[0] != 0);
    REQUIRE(glyphs[1] != 0);
    PrByteView data = prFontData(font);
    Array<uint8_t> file;
    file.append(data.data, uint32_t(data.size));
    Array<uint8_t> original = cffTable(file);
    REQUIRE(cffTopOperand(original, kCffRos) >= 0);
    CHECK((charsetCid(original, glyphs[0]) != glyphs[0] || charsetCid(original, glyphs[1]) != glyphs[1]));
    Array<uint8_t> cff;
    CHECK(prFontSubset(font, glyphs, 2, collect, &cff) == PrFontSubsetFormat_Cff);
    for (uint16_t glyph : glyphs)
        CHECK(charsetCid(cff, glyph) == glyph);
    CHECK(cffTopOperand(cff, kCffCidCount) >= int64_t(prFontGlyphCount(font)));
    const PrFont* subset = nullptr;
    REQUIRE(prFontCreate(BlobRef::adopt(prBlobCopy(withCff(file, cff))), 0, nullptr, &subset) == PrStatus_Ok);
    for (uint16_t glyph : glyphs) {
        CHECK(outline(subset, glyph) != "");
        CHECK(outline(subset, glyph) == outline(font, glyph));
    }
    prFontRelease(subset);
    prFontRelease(font);
}

TEST_CASE("a font whose file does not hold its outlines is subset as CFF, with the outlines that it draws") {
    // The subset is a bare CFF table, which opens in a CFF font's file in place of its own, with the glyph count of the
    // subset.
    const PrFont* container = open(PR_FONTS_DIR "/SFNT-CFF-Reference.otf");
    PrByteView data = prFontData(container);
    Array<uint8_t> file;
    file.append(data.data, uint32_t(data.size));
    auto reopened = [&](const PrFont* font, uint16_t glyph) {
        Array<uint8_t> cff;
        CHECK(prFontSubset(font, &glyph, 1, collect, &cff) == PrFontSubsetFormat_Cff);
        Array<uint8_t> rebuilt = withGlyphCount(withCff(file, cff), uint32_t(glyph) + 1);
        const PrFont* subset = nullptr;
        REQUIRE(prFontCreate(BlobRef::adopt(prBlobCopy(rebuilt)), 0, nullptr, &subset) == PrStatus_Ok);
        return subset;
    };
    // Each point of an outline is rounded to a thousandth of an em.
    auto near = [](const PrFont* a, const PrFont* b, uint16_t glyph) {
        PrPath* pa = prPathCreate();
        PrPath* pb = prPathCreate();
        prFontGlyphOutline(a, glyph, 0, prAffine2Identity(), pa);
        prFontGlyphOutline(b, glyph, 0, prAffine2Identity(), pb);
        bool same = prPathPointCount(pa) == prPathPointCount(pb) && prPathPointCount(pa) != 0;
        for (uint32_t i = 0; same && i < prPathPointCount(pa); ++i) {
            PrVec2 d = prPathPoints(pa)[i] - prPathPoints(pb)[i];
            same = prF32Abs(d.x) <= 0.001f && prF32Abs(d.y) <= 0.001f;
        }
        prPathDestroy(pa);
        prPathDestroy(pb);
        return same;
    };

    // CFF2 outlines, which are cubic as CFF's are.
    const PrFont* cff2 = open(PR_FONTS_DIR "/noto_handwriting-cff2_colr_1.otf");
    CHECK(prFontSubsetFormat(cff2) == PrFontSubsetFormat_Cff);
    uint16_t glyph = 1;
    while (glyph < prFontGlyphCount(cff2) && outline(cff2, glyph).isEmpty())
        ++glyph;
    const PrFont* subset = reopened(cff2, glyph);
    CHECK(near(subset, cff2, glyph));
    prFontRelease(subset);
    prFontRelease(cff2);

    // Synthetic bold: the subset holds the emboldened outline.
    const PrFont* font = open(PR_FONTS_DIR "/NotoSans[wdth,wght].ttf");
    PrFontDerivation bold = prFontDerivationDefault();
    bold.embolden = 0.02f;
    const PrFont* derived = prFontCreateDerived(font, &bold);
    CHECK(prFontSubsetFormat(derived) == PrFontSubsetFormat_Cff);
    uint16_t dot = prFontCodePointGlyph(font, '.');
    subset = reopened(derived, dot);
    PrRect drawn = prFontGlyphBounds(derived, dot);
    PrRect held = prFontGlyphBounds(subset, dot);
    CHECK(prF32Abs(held.left - drawn.left) <= 0.002f);
    CHECK(prF32Abs(held.right - drawn.right) <= 0.002f);
    CHECK(held.right - held.left > prFontGlyphBounds(font, dot).right - prFontGlyphBounds(font, dot).left);
    prFontRelease(subset);
    prFontRelease(derived);
    prFontRelease(font);
    prFontRelease(container);
}
