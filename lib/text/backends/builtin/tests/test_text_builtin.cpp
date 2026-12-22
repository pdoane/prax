// Prax's own shaper on chosen text. stress_text_builtin.cpp compares it with HarfBuzz over random text.

#include "pr/array.h"
#include "pr/blob_ref.h"
#include "pr/font.h"
#include "pr/string.h"
#include "pr/text_builtin.h"
#include "pr/text_harfbuzz.h"

#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

using namespace harness;

extern "C" int prTestTextBuiltinCApi(void);

namespace pr_impl {

using namespace pr;

namespace {

Array<uint8_t> readFont(const char* name) {
    return readFile(format("{}/{}", PR_FONTS_DIR, PrStringView(name)));
}

const PrFont* load(const Array<uint8_t>& bytes) {
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(BlobRef::adopt(prBlobCopy(bytes)), 0, nullptr, &font) == PrStatus_Ok);
    return font;
}

Array<PrTextGlyph> shape(PrTextShaper* shaper, const PrTextRun& run) {
    PrTextGlyphBuffer* glyphs = prTextGlyphBufferCreate();
    REQUIRE(prTextShaperShape(shaper, &run, glyphs) == PrStatus_Ok);
    Array<PrTextGlyph> out;
    out.append(prTextGlyphBufferGlyphs(glyphs), prTextGlyphBufferGlyphCount(glyphs));
    prTextGlyphBufferDestroy(glyphs);
    return out;
}

// Returns the position of each glyph along the run: its pen position plus its offset.
Array<PrVec2> positionsOf(const Array<PrTextGlyph>& glyphs) {
    Array<PrVec2> out;
    PrVec2 pen{0, 0};
    for (const PrTextGlyph& g : glyphs) {
        out.push(PrVec2{pen.x + g.offset.x, pen.y + g.offset.y});
        pen = PrVec2{pen.x + g.advance.x, pen.y + g.advance.y};
    }
    out.push(pen);
    return out;
}

// Checks that the shaper gives the glyphs and positions that HarfBuzz gives the run.
void checkLikeHarfBuzz(PrTextShaper* builtin, PrTextShaper* harfbuzz, const PrTextRun& run) {
    Array<PrTextGlyph> ours = shape(builtin, run);
    Array<PrTextGlyph> theirs = shape(harfbuzz, run);
    REQUIRE(ours.count() == theirs.count());
    Array<PrVec2> a = positionsOf(ours);
    Array<PrVec2> b = positionsOf(theirs);
    for (uint32_t i = 0; i < ours.count(); ++i) {
        CAPTURE(i);
        CHECK(ours[i].id == theirs[i].id);
        CHECK(ours[i].cluster == theirs[i].cluster);
    }
    for (uint32_t i = 0; i < a.count(); ++i) {
        CAPTURE(i);
        CHECK(a[i].x == doctest::Approx(b[i].x).epsilon(1e-4));
        CHECK(a[i].y == doctest::Approx(b[i].y).epsilon(1e-4));
    }
}

PrTextRun runOf(const PrFont* font, const char* text) {
    PrTextRun run{};
    run.font = font;
    run.text = PrStringView(text);
    return run;
}

// Returns the bytes of a font with a table appended, which the font does not have.
Array<uint8_t> withTable(const Array<uint8_t>& font, const char* tag, Span<const uint8_t> table) {
    auto uint16At = [&](uint32_t at) { return uint32_t(font[at]) << 8 | font[at + 1]; };
    auto uint32At = [&](uint32_t at) { return uint16At(at) << 16 | uint16At(at + 2); };
    uint32_t count = uint16At(4);
    Array<uint8_t> out;
    out.append(font.data(), 12);
    out[4] = uint8_t((count + 1) >> 8);
    out[5] = uint8_t(count + 1);
    uint32_t directory = 12 + (count + 1) * 16;
    Array<uint8_t> records;
    Array<uint8_t> tables;
    auto record = [&](const uint8_t* tag, uint32_t offset, uint32_t length) {
        records.append(tag, 4);
        for (int k = 0; k < 4; ++k)
            records.push(0);
        const uint32_t values[] = {offset, length};
        for (uint32_t v : values)
            for (int shift = 24; shift >= 0; shift -= 8)
                records.push(uint8_t(v >> shift));
    };
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t at = 12 + i * 16;
        uint32_t offset = uint32At(at + 8);
        uint32_t length = uint32At(at + 12);
        record(&font[at], directory + tables.count(), length);
        tables.append(font.data() + offset, length);
        while (tables.count() % 4 != 0)
            tables.push(0);
    }
    record(reinterpret_cast<const uint8_t*>(tag), directory + tables.count(), table.count());
    tables.append(table);
    out.append(records.span());
    out.append(tables.span());
    return out;
}

// Returns the bytes of a font with a kern table appended, which kerns the pair of glyphs by `value` units.
Array<uint8_t> withKernTable(const Array<uint8_t>& font, uint16_t left, uint16_t right, int16_t value) {
    const uint8_t kern[] = {
        0, 0, 0, 1,                                    // version 0, one subtable
        0, 0, 0, 20, 0, 1,                             // version, length, horizontal
        0, 1, 0, 6, 0, 0, 0, 0,                        // one pair
        uint8_t(left >> 8), uint8_t(left), uint8_t(right >> 8), uint8_t(right),
        uint8_t(uint16_t(value) >> 8), uint8_t(uint16_t(value)),
    };
    return withTable(font, "kern", Span(kern));
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public headers compile as C") {
    CHECK(prTestTextBuiltinCApi() == 0);
}

TEST_CASE("Latin, Greek and Cyrillic text kerns as HarfBuzz kerns it") {
    PrTextShaper* builtin = prTextBuiltinCreate();
    PrTextShaper* harfbuzz = prTextHarfBuzzCreate();
    const char* const files[] = {
        "NotoSans[wdth,wght].ttf", "NotoSerif[wdth,wght].ttf", "Tinos-Regular.ttf", "Arimo-Regular.ttf",
    };
    for (const char* file : files) {
        CAPTURE(file);
        Array<uint8_t> bytes = readFont(file);
        const PrFont* font = load(bytes);
        const char* const texts[] = {"AVATAR To We Ty yo P. LT", "Ταυτότητα ΑΥΤΟ", "Тест ТЬМА Гоу"};
        for (const char* text : texts) {
            CAPTURE(text);
            checkLikeHarfBuzz(builtin, harfbuzz, runOf(font, text));
        }
        prFontRelease(font);
    }
    prTextShaperDestroy(harfbuzz);
    prTextShaperDestroy(builtin);
}

TEST_CASE("a variable font kerns at its instance, as HarfBuzz varies its kerning") {
    PrTextShaper* builtin = prTextBuiltinCreate();
    PrTextShaper* harfbuzz = prTextHarfBuzzCreate();
    Array<uint8_t> bytes = readFont("NotoSans[wdth,wght].ttf");
    const PrFont* font = load(bytes);
    const float weights[] = {100.0f, 900.0f};
    for (float weight : weights) {
        PrFontVariation variation{PR_FONT_TAG('w', 'g', 'h', 't'), weight};
        PrFontDerivation d = prFontDerivationDefault();
        d.variations = &variation;
        d.variationCount = 1;
        const PrFont* instance = prFontCreateDerived(font, &d);
        checkLikeHarfBuzz(builtin, harfbuzz, runOf(instance, "AVATAR To We Ty yo"));
        prFontRelease(instance);
    }
    prFontRelease(font);
    prTextShaperDestroy(harfbuzz);
    prTextShaperDestroy(builtin);
}

TEST_CASE("a run without kerning advances by the font's advances alone") {
    PrTextShaper* builtin = prTextBuiltinCreate();
    Array<uint8_t> bytes = readFont("NotoSans[wdth,wght].ttf");
    const PrFont* font = load(bytes);
    PrTextRun run = runOf(font, "AVATAR");
    float kerned = positionsOf(shape(builtin, run)).last().x;
    run.kerning = PrTextKerning_None;
    for (const PrTextGlyph& g : shape(builtin, run))
        CHECK(g.advance.x == doctest::Approx(prFontGlyphAdvance(font, g.id, 0)));
    // The font kerns these pairs closer.
    CHECK(kerned < positionsOf(shape(builtin, run)).last().x - 0.05f);
    prFontRelease(font);
    prTextShaperDestroy(builtin);
}

TEST_CASE("a right-to-left run comes out in visual order, its clusters descending") {
    PrTextShaper* builtin = prTextBuiltinCreate();
    PrTextShaper* harfbuzz = prTextHarfBuzzCreate();
    Array<uint8_t> bytes = readFont("NotoSansHebrew[wdth,wght].ttf");
    const PrFont* font = load(bytes);
    PrTextRun run = runOf(font, "\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d");
    run.direction = PrTextDirection_Rtl;
    Array<PrTextGlyph> glyphs = shape(builtin, run);
    REQUIRE(glyphs.count() == 4);
    CHECK(glyphs[0].cluster > glyphs[3].cluster);
    checkLikeHarfBuzz(builtin, harfbuzz, run);
    prFontRelease(font);
    prTextShaperDestroy(harfbuzz);
    prTextShaperDestroy(builtin);
}

TEST_CASE("a font whose GPOS does not kern kerns by its kern table") {
    PrTextShaper* builtin = prTextBuiltinCreate();
    Array<uint8_t> ahem = readFont("Ahem.ttf");
    const PrFont* plain = load(ahem);
    uint16_t a = prFontCodePointGlyph(plain, 'A');
    uint16_t b = prFontCodePointGlyph(plain, 'B');
    Array<uint8_t> kerned = withKernTable(ahem, a, b, -100);
    const PrFont* font = load(kerned);
    Array<PrTextGlyph> glyphs = shape(builtin, runOf(font, "AB"));
    REQUIRE(glyphs.count() == 2);
    float units = float(prFontMetrics(font).unitsPerEm);
    // The two glyphs share the space that they lose between them.
    float start = prFontGlyphAdvance(font, a, 0) - 100 / units;
    CHECK(glyphs[0].advance.x + glyphs[1].offset.x == doctest::Approx(start));
    CHECK(glyphs[0].advance.x + glyphs[1].advance.x == doctest::Approx(start + prFontGlyphAdvance(font, b, 0)));
    prFontRelease(font);
    prFontRelease(plain);
    prTextShaperDestroy(builtin);
}

TEST_CASE("the classes of a kerx table are byte offsets into its values") {
    PrTextShaper* builtin = prTextBuiltinCreate();
    Array<uint8_t> ahem = readFont("Ahem.ttf");
    const PrFont* plain = load(ahem);
    uint8_t a = uint8_t(prFontCodePointGlyph(plain, 'A'));
    uint8_t b = uint8_t(prFontCodePointGlyph(plain, 'B'));
    const uint8_t kerx[] = {
        0, 2, 0, 0, 0, 0, 0, 1,                            // version 2, one subtable
        0, 0, 0, 52, 0, 0, 0, 2, 0, 0, 0, 0,               // length, pairs of classes, not variable
        0, 0, 0, 4, 0, 0, 0, 28, 0, 0, 0, 36, 0, 0, 0, 44, // the bytes of a row, both classes, the values
        0, 8, 0, a, 0, 1, 0, 4,                            // the left class of A is the second row
        0, 8, 0, b, 0, 1, 0, 2,                            // the right class of B is the second column
        0, 0, 0, 0, 0, 0, 0xff, 0x9c,                      // -100 where the two meet
    };
    Array<uint8_t> kerned = withTable(ahem, "kerx", Span(kerx));
    const PrFont* font = load(kerned);
    float width = positionsOf(shape(builtin, runOf(plain, "AB"))).last().x;
    float units = float(prFontMetrics(font).unitsPerEm);
    CHECK(positionsOf(shape(builtin, runOf(font, "AB"))).last().x == doctest::Approx(width - 100 / units));
    CHECK(positionsOf(shape(builtin, runOf(font, "BA"))).last().x == doctest::Approx(width));
    prFontRelease(font);
    prFontRelease(plain);
    prTextShaperDestroy(builtin);
}

TEST_CASE("a trak table spaces glyphs by the size of the run") {
    PrTextShaper* builtin = prTextBuiltinCreate();
    PrTextShaper* harfbuzz = prTextHarfBuzzCreate();
    const uint8_t trak[] = {
        0, 1, 0, 0, 0, 0, 0, 12, 0, 0, 0, 0,            // version 1, the horizontal data
        0, 1, 0, 2, 0, 0, 0, 28,                        // one track, two sizes
        0, 0, 0, 0, 1, 0, 0, 36,                        // track 0 and its values
        0, 10, 0, 0, 0, 20, 0, 0,                       // sizes 10 and 20
        0, 100, 0, 0,                                   // 100 units, and none
    };
    // Core Text tracks only fonts with a STAT table.
    const uint8_t stat[] = {0, 1, 0, 1, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    Array<uint8_t> ahem = readFont("Ahem.ttf");
    Array<uint8_t> styled = withTable(ahem, "STAT", Span(stat));
    Array<uint8_t> tracked = withTable(styled, "trak", Span(trak));
    const PrFont* font = load(tracked);
    float units = float(prFontMetrics(font).unitsPerEm);
    float advance = prFontGlyphAdvance(font, prFontCodePointGlyph(font, 'A'), 0);
    PrTextRun run = runOf(font, "AB");
    struct Tracked {
        float size;
        float space;
    };
    const Tracked kCases[] = {{10, 100}, {15, 50}, {20, 0}, {0, 80}};
    for (const Tracked& expected : kCases) {
        CAPTURE(expected.size);
        run.size = expected.size;
        CHECK(shape(builtin, run)[0].advance.x == doctest::Approx(advance + expected.space / units));
        checkLikeHarfBuzz(builtin, harfbuzz, run);
    }
    prFontRelease(font);
    prTextShaperDestroy(harfbuzz);
    prTextShaperDestroy(builtin);
}

TEST_CASE("a vertical run stands each glyph at its vertical origin") {
    PrTextShaper* builtin = prTextBuiltinCreate();
    Array<uint8_t> bytes = readFont("NotoSansJP-VF.otf");
    const PrFont* font = load(bytes);
    PrTextRun run = runOf(font, "\xe6\xbc\xa2\xe5\xad\x97");
    run.axis = PrTextAxis_Vertical;
    for (const PrTextGlyph& g : shape(builtin, run)) {
        PrVec2 origin = prFontGlyphVerticalOrigin(font, g.id);
        CHECK(g.offset.x == doctest::Approx(-origin.x));
        CHECK(g.offset.y == doctest::Approx(-origin.y));
        CHECK(g.advance.y == doctest::Approx(prFontGlyphVerticalAdvance(font, g.id)));
    }
    prFontRelease(font);
    prTextShaperDestroy(builtin);
}

TEST_CASE("Arabic letters join, and marks stand on them, as in HarfBuzz") {
    PrTextShaper* builtin = prTextBuiltinCreate();
    PrTextShaper* harfbuzz = prTextHarfBuzzCreate();
    Array<uint8_t> bytes = readFont("NotoSansArabic[wdth,wght].ttf");
    const PrFont* font = load(bytes);
    PrTextRun run = runOf(font, "\u0627\u0644\u0633\u064E\u0651\u0644\u0627\u0645");
    run.direction = PrTextDirection_Rtl;
    run.script = PrScript_Arab;
    checkLikeHarfBuzz(builtin, harfbuzz, run);
    // A letter joins to the text around the run.
    PrTextRun alone = runOf(font, "\u0633");
    alone.direction = PrTextDirection_Rtl;
    alone.script = PrScript_Arab;
    uint16_t isolated = shape(builtin, alone)[0].id;
    alone.before = "\u0633";
    alone.after = "\u0633";
    CHECK(shape(builtin, alone)[0].id != isolated);
    checkLikeHarfBuzz(builtin, harfbuzz, alone);
    prFontRelease(font);
    prTextShaperDestroy(harfbuzz);
    prTextShaperDestroy(builtin);
}

TEST_CASE("syllables are reordered, and their letters joined, as in HarfBuzz") {
    // Words with a repha, prebase vowel signs, conjuncts and split vowels, and a syllable that breaks the grammar.
    struct Word {
        const char* font;
        PrScript script;
        const char* text;
    };
    const Word kWords[] = {
        {"NotoSansDevanagari[wdth,wght].ttf", PrScript_Deva, "\u0915\u094D\u0937\u093F"},
        {"NotoSansDevanagari[wdth,wght].ttf", PrScript_Deva, "\u0927\u0930\u094D\u092E\u093F\u0915"},
        {"NotoSansDevanagari[wdth,wght].ttf", PrScript_Deva, "\u093F\u0915"},
        {"NotoSansBengali[wdth,wght].ttf", PrScript_Beng, "\u09AD\u09CD\u09B0\u09BE\u09A4\u09C3\u09A4\u09CD\u09AC\u09CB"},
        {"NotoSansTaiTham.ttf", PrScript_Lana, "\u1A20\u1A55\u1A6E\u1A60\u1A20"},
        {"NotoSansMongolian-Regular.ttf", PrScript_Mong, "\u182E\u1823\u1829\u182D\u1823\u182F"},
    };
    PrTextShaper* builtin = prTextBuiltinCreate();
    PrTextShaper* harfbuzz = prTextHarfBuzzCreate();
    for (const Word& word : kWords) {
        CAPTURE(word.text);
        Array<uint8_t> bytes = readFont(word.font);
        const PrFont* font = load(bytes);
        PrTextRun run = runOf(font, word.text);
        run.script = word.script;
        checkLikeHarfBuzz(builtin, harfbuzz, run);
        prFontRelease(font);
    }
    // The vowel sign is written after the letter, and drawn before it.
    Array<uint8_t> bytes = readFont(kWords[0].font);
    const PrFont* font = load(bytes);
    PrTextRun run = runOf(font, "\u0915\u093F");
    run.script = PrScript_Deva;
    Array<PrTextGlyph> glyphs = shape(builtin, run);
    REQUIRE(glyphs.count() == 2);
    CHECK(glyphs[1].id == prFontCodePointGlyph(font, 0x915));
    prFontRelease(font);
    prTextShaperDestroy(harfbuzz);
    prTextShaperDestroy(builtin);
}

TEST_CASE("an ignorable character gives no glyph") {
    PrTextShaper* builtin = prTextBuiltinCreate();
    Array<uint8_t> bytes = readFont("NotoSans[wdth,wght].ttf");
    const PrFont* font = load(bytes);
    Array<PrTextGlyph> glyphs = shape(builtin, runOf(font, "a\u200B\u2060b"));
    REQUIRE(glyphs.count() == 2);
    CHECK(glyphs[0].cluster == 0);
    CHECK(glyphs[1].cluster == 7);
    prFontRelease(font);
    prTextShaperDestroy(builtin);
}
