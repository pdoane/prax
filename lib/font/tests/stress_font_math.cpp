// lib/font's stress test of the MATH table (./dev.sh stress font): a math font of the build's test fonts with its MATH
// table cut to each length, and with its first offsets past its end, read through every call that reads the table,
// which reads the table's fallbacks or what is left of it, and never past its end. What the cases cannot see, a read
// out of bounds, the sanitizer build sees: `./dev.sh stress asan font`.

#include "pr/array.h"
#include "pr/blob.h"
#include "pr/blob_ref.h"
#include "pr/file.h"
#include "pr/font.h"
#include "pr/font_math.h"
#include "pr/string.h"

#include "tools/harness/font_tables.h"
#include "tools/harness/harness_files.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// A copy of exactly `bytes`, so that a read past them is a read past the allocation.
Array<uint8_t> copyOf(PrByteView bytes) {
    Array<uint8_t> out;
    out.append(bytes.data, uint32_t(bytes.size));
    return out;
}

constexpr uint32_t kMath = PR_FONT_TAG('M', 'A', 'T', 'H');

// The step between the lengths that a table is cut to, past its first bytes, which are cut at every length.
constexpr uint32_t kTableStep = 97;
constexpr uint32_t kTableEveryLength = 256;

// Reads every MATH value at glyphs inside and past the font. Returns what is wrong, or an empty string.
String readMath(const PrFont* font) {
    if (!(prFontMathConstants(font)->scriptScriptPercentScaleDown > 0))
        return "a constant does not fall back";
    const uint16_t glyphs[] = {9, 71, 1006, 2981, 0xFFFF};
    const PrFontMathAxis axes[] = {PrFontMathAxis_Horizontal, PrFontMathAxis_Vertical};
    for (uint16_t glyph : glyphs) {
        prFontMathGlyphItalicsCorrection(font, glyph);
        prFontMathGlyphTopAccentAttachment(font, glyph);
        prFontMathGlyphIsExtendedShape(font, glyph);
        prFontMathGlyphKern(font, glyph, PrFontMathCorner_BottomRight, 0.5f);
        prFontMathGlyphPreferredAdvance(font, glyph);
        for (PrFontMathAxis axis : axes) {
            uint32_t parts = prFontMathGlyphPartCount(font, glyph, axis);
            for (uint32_t i = 0; i < parts; ++i)
                prFontMathGlyphPart(font, glyph, axis, i);
            PrFontMathStretchInfo info{};
            PrFontGlyph out[64];
            if (prFontMathGlyphStretch(font, glyph, axis, 20, &info, out, 64) >= 0x10000)
                return format("glyph {} stretches to too many glyphs", glyph);
        }
    }
    return {};
}

String tableCut(PrByteView file, PrStringView tag) {
    if (tag != "MATH")
        return format("no reads of the table {} are known", tag);
    Array<uint8_t> font = copyOf(file);
    Array<uint8_t> table = tableOf(font, kMath);
    if (table.isEmpty())
        return "the font has no MATH table";
    for (uint32_t size = 0; size < table.count(); size += size < kTableEveryLength ? 1 : kTableStep) {
        Array<uint8_t> cut;
        cut.append(table.data(), size);
        Array<uint8_t> past = cut;
        for (uint32_t at = 4; at + 2 <= past.count() && at < 10; at += 2)
            set16(past, at, 0xFFF0);
        const Array<uint8_t>* const tables[] = {&cut, &past};
        for (const Array<uint8_t>* each : tables) {
            const PrFont* made = nullptr;
            if (prFontCreate(BlobRef::adopt(prBlobCopy(withTable(font, kMath, *each))), 0, nullptr, &made) !=
                    PrStatus_Ok)
                return format("cut to {} bytes, the font does not open", size);
            String wrong = readMath(made);
            prFontRelease(made);
            if (!wrong.isEmpty())
                return format("cut to {} bytes{}: {}", size, each == &past ? ", its offsets past the end" : "", wrong);
        }
    }
    return {};
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("font: a MATH table cut to any length, or with offsets past its end, reads within it") {
    BlobRef file = BlobRef::adopt(prFileOpen(systemFiles(), PR_TEST_FONTS_DIR "/NewCMMath-Regular.otf"));
    REQUIRE(file.get() != nullptr);
    CHECK(tableCut(prBlobBytes(file.get()), "MATH") == "");
}
