// Shaped text: what a host measures and breaks without a layout tree.

#include "pr/array.h"
#include "pr/font_set.h"
#include "pr/span.h"
#include "pr/string.h"
#include "pr/text_harfbuzz.h"
#include "pr/text_shaping.h"

#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;
using namespace pr;

namespace {

// A shaping in Noto Sans and Noto Sans Arabic, with what it needs.
struct Shaped {
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextHarfBuzzCreate();
    PrTextFont* font = nullptr;
    PrTextFont* english = nullptr;      // the same font, for text in English, which hyphenates by its rules
    PrTextShaping* shaping = prTextShapingCreate();
    PrTextShapingScratch* scratch = prTextShapingScratchCreate();
    String text;
    float tabSize = 0;
    float tabMinimum = 0;
    PrTextObjectBreak objectBreak = PrTextObjectBreak_Unicode;

    Shaped() {
        const char* const names[] = {"NotoSans[wdth,wght].ttf", "NotoSansArabic[wdth,wght].ttf"};
        for (const char* name : names) {
            String path = format("{}/{}", PR_FONTS_DIR, PrStringView(name));
            const PrFont* PR_NULLABLE face = nullptr;
            REQUIRE(prFontCreate(openFile(path), 0, nullptr, &face) == PrStatus_Ok);
            PrFontFaceDescriptor descriptor = prFontFaceDescriptorDefault();
            prFontSetAdd(fonts, &descriptor, face);
            prFontRelease(face);
        }
        PrFontFamily families[] = {prFontFamilyFromName("Noto Sans"), prFontFamilyFromName("Noto Sans Arabic")};
        PrTextFontDesc desc{.set = fonts, .families = families, .familyCount = 2, .style = prFontStyleDefault()};
        font = prTextFontCreate(&desc);
        desc.locale = prLocaleFromTag("en-US");
        english = prTextFontCreate(&desc);
    }

    ~Shaped() {
        prTextShapingDestroy(shaping);
        prTextShapingScratchDestroy(scratch);
        prTextFontRelease(font);
        prTextFontRelease(english);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
    }

    // Returns a piece of the text from `start` to `end` in the font.
    PrTextPiece piece(uint32_t start, uint32_t end, PrTextBreakStyle style = {}) {
        return PrTextPiece{.kind = PrTextPieceKind_Text, .start = start, .end = end, .font = font, .breakStyle = style};
    }

    // Sets text in English, whose hyphens are `hyphens`, in one piece that `edit` may change.
    template <typename Edit>
    void setEnglish(PrStringView value, PrTextHyphens hyphens, Edit edit) {
        PrTextPiece pieces[] = {piece(0, uint32_t(value.size), PrTextBreakStyle{.hyphens = hyphens})};
        pieces[0].font = english;
        edit(pieces[0]);
        set(value, pieces);
    }
    void setEnglish(PrStringView value, PrTextHyphens hyphens) {
        setEnglish(value, hyphens, [](PrTextPiece&) {});
    }

    // Returns the offsets of the text's hyphenation opportunities.
    Array<uint32_t> hyphens() {
        PrTextShapingInfo info = prTextShapingInfo(shaping);
        Array<uint32_t> found;
        for (uint32_t at = 0; at <= text.count(); ++at) {
            if (prTextShapingHyphenAt(&info, at) != nullptr)
                found.push(at);
        }
        return found;
    }

    // Returns the advance of the hyphen of the opportunity at `offset`.
    float hyphenAdvance(uint32_t offset) {
        PrTextShapingInfo info = prTextShapingInfo(shaping);
        const PrTextShapedHyphen* hyphen = prTextShapingHyphenAt(&info, offset);
        REQUIRE(hyphen != nullptr);
        return hyphen->advance;
    }

    // Returns where a line from `start` in `width` breaks, with `noHyphen` and `hyphenZone` as given.
    uint32_t breakLine(uint32_t start, float width, bool noHyphen = false, float hyphenZone = 0) {
        PrTextShapingLine line{.start = start, .end = text.count(), .noHyphen = noHyphen, .hyphenZone = hyphenZone};
        return prTextShapingBreakLine(shaping, text, &line, width, nullptr);
    }

    void set(PrStringView value, Span<const PrTextPiece> pieces, PrTextDirection direction = PrTextDirection_Ltr,
            const PrTextSpaceFlags* spaces = nullptr) {
        text = value;
        PrTextShapingDesc desc{
            .text = text,
            .pieces = pieces.data(),
            .pieceCount = pieces.count(),
            .direction = direction,
            .shaper = shaper,
            .spaces = spaces,
            .tabSize = tabSize,
            .tabMinimum = tabMinimum,
            .objectBreak = objectBreak,
        };
        prTextShapingSet(shaping, &desc, scratch);
    }

    void set(PrStringView value, PrTextBreakStyle style = {}) {
        const PrTextPiece pieces[] = {piece(0, uint32_t(value.size), style)};
        set(value, pieces);
    }

    float width(uint32_t start, uint32_t end, const float* positions = nullptr, bool noHyphen = false) {
        PrTextShapingLine line{.start = start, .end = end, .positions = positions, .noHyphen = noHyphen};
        return prTextShapingLineWidth(shaping, &line);
    }

    // Returns the end of each line in `width`, or in the width that `widths` gives each line. `widths` must not be
    // empty, and its last width is that of every line past it.
    Array<uint32_t> ends(Span<const float> widths, const float* positions = nullptr, PrTextWordBreaks* words = nullptr) {
        Array<uint32_t> found;
        uint32_t size = text.count();
        uint32_t last = widths.count() - 1;
        for (uint32_t start = 0; start < size;) {
            float width = widths[found.count() < last ? found.count() : last];
            PrTextShapingLine line{.start = start, .end = size, .positions = positions};
            start = prTextShapingBreakLine(shaping, text, &line, width, words);
            found.push(start);
        }
        return found;
    }
    Array<uint32_t> ends(float width, const float* positions = nullptr, PrTextWordBreaks* words = nullptr) {
        return ends(Span<const float>(&width, 1), positions, words);
    }
};

using Ends = Array<uint32_t>;

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a shaping breaks at any width without shaping again, each line in the width its host gives it") {
    Shaped s;
    s.set("one two three");
    uint32_t glyphs = prTextShapingInfo(s.shaping).glyphCount;
    CHECK(glyphs == 13);
    float one = s.width(0, 3);
    float three = s.width(8, 13);
    CHECK(s.ends(1000) == Ends({13}));
    CHECK(s.ends(three + 1) == Ends({4, 8, 13}));
    // A host beside a float narrows the lines it reaches.
    const float widths[] = {one + 1, 1000};
    CHECK(s.ends(widths) == Ends({4, 13}));
    CHECK(prTextShapingInfo(s.shaping).glyphCount == glyphs);
}

TEST_CASE("the white space that a line ends in hangs, and a line feed forces a break") {
    Shaped s;
    s.set("ab   cd");
    float ab = s.width(0, 2);
    CHECK(s.width(0, 5) == doctest::Approx(ab));
    // The spaces hang past the width, and the line takes them.
    CHECK(s.ends(ab + 0.5f) == Ends({5, 7}));
    s.set("ab\ncd");
    CHECK(s.ends(1000) == Ends({3, 5}));
}

TEST_CASE("a shaping's intrinsic sizes break at every opportunity and at forced breaks") {
    Shaped s;
    s.set("one two\nthree");
    PrTextIntrinsic sizes = prTextShapingIntrinsic(s.shaping, 0, 13, nullptr, nullptr);
    CHECK(sizes.minContent == doctest::Approx(s.width(8, 13)));
    CHECK(sizes.maxContent == doctest::Approx(s.width(0, 7)));
}

TEST_CASE("an empty shaping has one segment and nothing to measure") {
    Shaped s;
    s.set("");
    CHECK(prTextShapingInfo(s.shaping).segmentCount == 1);
    CHECK(prTextShapingInfo(s.shaping).glyphCount == 0);
    PrTextIntrinsic sizes = prTextShapingIntrinsic(s.shaping, 0, 0, nullptr, nullptr);
    CHECK(sizes.minContent == 0);
    CHECK(sizes.maxContent == 0);
    PrTextShapingLine line{};
    CHECK(prTextShapingBreakLine(s.shaping, s.text, &line, 100, nullptr) == 0);
}

TEST_CASE("a host gives an object its advance, and a line may break beside it") {
    Shaped s;
    PrStringView text = "ab\xef\xbf\xbc" "cd";
    PrTextPiece object{.kind = PrTextPieceKind_Object, .start = 2, .end = 5};
    s.objectBreak = PrTextObjectBreak_Around;
    const PrTextPiece pieces[] = {s.piece(0, 2), object, s.piece(5, 7)};
    s.set(text, pieces);
    const PrUnicodeLineBreak* breaks = prTextShapingInfo(s.shaping).breaks;
    CHECK(breaks[2] == PrUnicodeLineBreak_Allowed);
    CHECK(breaks[5] == PrUnicodeLineBreak_Allowed);

    float advances[] = {0, 100, 0};
    float positions[8];
    prTextShapingPositions(s.shaping, prTextShapingInfo(s.shaping).segments, advances, positions);
    float plain = s.width(0, 7);
    CHECK(s.width(0, 7, positions) == doctest::Approx(plain + 100));
    float ab = s.width(0, 2, positions);
    CHECK(s.ends(ab + 110, positions) == Ends({5, 7}));
    CHECK(s.ends(ab + 50, positions) == Ends({2, 5, 7}));
    PrTextIntrinsic sizes = prTextShapingIntrinsic(s.shaping, 0, 7, positions, positions);
    CHECK(sizes.minContent >= 100);
    CHECK(sizes.maxContent == doctest::Approx(plain + 100));
}

TEST_CASE("a Break piece with no bytes starts a new segment, with an inline box's edges in the positions") {
    Shaped s;
    PrTextPiece open{.kind = PrTextPieceKind_Open, .start = 0, .end = 0};
    PrTextPiece close{.kind = PrTextPieceKind_Close, .start = 2, .end = 2};
    PrTextPiece block{.kind = PrTextPieceKind_Break, .start = 2, .end = 2};
    const PrTextPiece pieces[] = {open, s.piece(0, 2), close, block, s.piece(2, 4)};
    s.set("abcd", pieces);
    REQUIRE(prTextShapingInfo(s.shaping).segmentCount == 2);
    const PrTextShapingSegment* segments = prTextShapingInfo(s.shaping).segments;
    CHECK(segments[0].byteEnd == 2);
    CHECK(segments[0].pieceEnd == 3);
    CHECK(segments[1].byteStart == 2);
    CHECK(segments[1].pieceStart == 4);
    // A segment ends in a mandatory break, so a line stops there.
    CHECK(prTextShapingInfo(s.shaping).breaks[2] == PrUnicodeLineBreak_Mandatory);

    float advances[] = {7, 0, 5, 0, 0};
    float positions[5];
    prTextShapingPositions(s.shaping, &segments[0], advances, positions);
    CHECK(positions[0] == 0);
    CHECK(s.width(0, 2, positions) == doctest::Approx(s.width(0, 2) + 12));
}

TEST_CASE("a host says where lines do not wrap, by the piece around an opportunity and by each space") {
    Shaped s;
    PrTextPiece piece = s.piece(0, 3);
    piece.noWrap = true;
    const PrTextPiece noWrap[] = {piece};
    s.set("a-b", noWrap);
    CHECK(prTextShapingInfo(s.shaping).breaks[2] == PrUnicodeLineBreak_Prohibited);

    // The opportunity between two pieces follows the nearest Open piece that holds both of them.
    PrTextPiece open{.kind = PrTextPieceKind_Open, .noWrap = true};
    PrTextPiece close{.kind = PrTextPieceKind_Close, .start = 3, .end = 3};
    const PrTextPiece held[] = {open, s.piece(0, 2), s.piece(2, 3), close};
    s.set("a-b", held);
    CHECK(prTextShapingInfo(s.shaping).breaks[2] == PrUnicodeLineBreak_Prohibited);
    const PrTextPiece apart[] = {s.piece(0, 2), s.piece(2, 3)};
    s.set("a-b", apart);
    CHECK(prTextShapingInfo(s.shaping).breaks[2] == PrUnicodeLineBreak_Allowed);

    // An opportunity after white space belongs to the white space, whatever holds it.
    PrTextSpaceFlags wraps[] = {0, PrTextSpaceFlag_Hangs | PrTextSpaceFlag_Wraps, 0};
    s.set("a b", noWrap, PrTextDirection_Ltr, wraps);
    CHECK(prTextShapingInfo(s.shaping).breaks[2] == PrUnicodeLineBreak_Allowed);
    PrTextSpaceFlags stays[] = {0, PrTextSpaceFlag_Hangs, 0};
    const PrTextPiece wrapping[] = {s.piece(0, 3)};
    s.set("a b", wrapping, PrTextDirection_Ltr, stays);
    CHECK(prTextShapingInfo(s.shaping).breaks[2] == PrUnicodeLineBreak_Prohibited);

    PrTextPiece spaces = s.piece(0, 4);
    spaces.breakSpaces = true;
    const PrTextPiece breakSpaces[] = {spaces};
    s.set("a  b", breakSpaces);
    CHECK(prTextShapingInfo(s.shaping).breaks[2] == PrUnicodeLineBreak_Allowed);
}

TEST_CASE("a preserved tab shapes into nothing and advances to the stops that its host gives, from where the line starts") {
    Shaped s;
    s.tabSize = 40;
    s.tabMinimum = 5;
    PrTextSpaceFlags spaces[] = {0, PrTextSpaceFlag_Tab | PrTextSpaceFlag_Hangs, 0};
    const PrTextPiece pieces[] = {s.piece(0, 3)};
    s.set("a\tb", pieces, PrTextDirection_Ltr, spaces);
    CHECK(prTextShapingInfo(s.shaping).glyphCount == 2);
    float a = s.width(0, 1);
    float b = s.width(2, 3);
    CHECK(s.width(0, 3) == doctest::Approx(40 + b));
    // From this origin, the next stop is 1 px past the a, which is nearer than the least advance of a tab.
    PrTextShapingLine shifted{.end = 3, .origin = 39 - a};
    CHECK(prTextShapingLineWidth(s.shaping, &shifted) == doctest::Approx(a + 41 + b));
}

TEST_CASE("a host chooses where a line may break beside an object") {
    Shaped s;
    // A no-break space before the object, and a word joiner after it.
    PrStringView text = "a\xc2\xa0\xef\xbf\xbc\xe2\x81\xa0" "b";
    PrTextPiece object{.kind = PrTextPieceKind_Object, .start = 3, .end = 6};
    const PrTextPiece pieces[] = {s.piece(0, 3), object, s.piece(6, 10)};
    s.set(text, pieces);
    CHECK(prTextShapingInfo(s.shaping).breaks[3] == PrUnicodeLineBreak_Prohibited);
    CHECK(prTextShapingInfo(s.shaping).breaks[6] == PrUnicodeLineBreak_Prohibited);
    s.objectBreak = PrTextObjectBreak_Around;
    s.set(text, pieces);
    CHECK(prTextShapingInfo(s.shaping).breaks[3] == PrUnicodeLineBreak_Allowed);
    CHECK(prTextShapingInfo(s.shaping).breaks[6] == PrUnicodeLineBreak_Prohibited);
}

TEST_CASE("overflow-wrap breaks a word that fits on no line, and only anywhere counts for the narrowest width") {
    Shaped s;
    PrTextBreakStyle breakWord{.overflowWrap = PrTextOverflowWrap_BreakWord};
    s.set("abcdef", breakWord);
    CHECK(prTextShapingInfo(s.shaping).emergency == nullptr);
    float abc = s.width(0, 3);
    PrTextWordBreaks* words = prTextWordBreaksCreate();
    CHECK(s.ends(abc + 0.5f, nullptr, words) == Ends({3, 6}));
    prTextWordBreaksClear(words);
    prTextWordBreaksDestroy(words);
    // Without memory for the word, each line finds its opportunities again and gets the same answer.
    CHECK(s.ends(abc + 0.5f) == Ends({3, 6}));
    CHECK(prTextShapingIntrinsic(s.shaping, 0, 6, nullptr, nullptr).minContent == doctest::Approx(s.width(0, 6)));

    s.set("abcdef", PrTextBreakStyle{.overflowWrap = PrTextOverflowWrap_Anywhere});
    CHECK(prTextShapingInfo(s.shaping).emergency != nullptr);
    CHECK(s.ends(abc + 0.5f) == Ends({3, 6}));
    CHECK(prTextShapingIntrinsic(s.shaping, 0, 6, nullptr, nullptr).minContent < s.width(0, 6));

    s.set("abcdef");
    CHECK(s.ends(abc + 0.5f) == Ends({6}));
}

TEST_CASE("a line's runs are in visual order, with the white space that ends it at its paragraph's level") {
    Shaped s;
    PrStringView text = "abc \xd8\xb3\xd9\x84\xd8\xa7\xd9\x85";
    uint32_t size = uint32_t(text.size);
    const PrTextPiece pieces[] = {s.piece(0, size)};
    s.set(text, pieces, PrTextDirection_Rtl);
    CHECK(prTextShapingParagraphLevel(s.shaping, 0) == 1);
    REQUIRE(prTextShapingInfo(s.shaping).levels != nullptr);
    uint32_t count = prTextShapingLineRuns(s.shaping, 0, size, size, nullptr, 0);
    REQUIRE(count >= 2);
    Array<PrTextLineRun> parts(count);
    CHECK(prTextShapingLineRuns(s.shaping, 0, size, size, parts.data(), count) == count);
    // The Arabic goes left of the Latin.
    CHECK(parts[0].start >= 4);
    CHECK(parts.last().start == 0);

    // The glyphs of a right-to-left run are in the order of the text, as every run's are.
    const PrTextShapedGlyph* glyphs = prTextShapingInfo(s.shaping).glyphs;
    for (uint32_t g = 1; g < prTextShapingInfo(s.shaping).glyphCount; ++g)
        CHECK(glyphs[g - 1].cluster <= glyphs[g].cluster);

    // A line that ends in white space gives it the paragraph's level.
    const PrTextPiece trailing[] = {s.piece(0, 5)};
    s.set("abc  ", trailing, PrTextDirection_Rtl);
    count = prTextShapingLineRuns(s.shaping, 0, 5, 3, nullptr, 0);
    REQUIRE(count == 2);
    PrTextLineRun two[2];
    prTextShapingLineRuns(s.shaping, 0, 5, 3, two, 2);
    CHECK(two[0].start == 3);
    CHECK(two[0].level == 1);
    CHECK(two[1].start == 0);
}

TEST_CASE("a piece's letter and word spacing widen its advances by their px, and Arabic takes no letter spacing") {
    Shaped s;
    // An e with a combining acute is one typographic character unit.
    PrStringView text = "ab e\xcc\x81";
    uint32_t size = uint32_t(text.size);
    s.set(text);
    float plain = s.width(0, size);
    PrTextPiece spaced = s.piece(0, size);
    spaced.letterSpacing = 2;
    spaced.wordSpacing = 5;
    const PrTextPiece spacedPieces[] = {spaced};
    s.set(text, spacedPieces);
    CHECK(s.width(0, size) == doctest::Approx(plain + 4 * 2 + 5));
    // The space after a character is part of its advance.
    CHECK(s.width(0, 1) == doctest::Approx(prTextShapingInfo(s.shaping).advances[0]));

    // Arabic letters, which join, take no letter spacing.
    PrStringView arabic = "\xd8\xb3\xd9\x84";
    const PrTextPiece arabicPieces[] = {s.piece(0, 4)};
    s.set(arabic, arabicPieces, PrTextDirection_Rtl);
    float joined = s.width(0, 4);
    PrTextPiece rtl = s.piece(0, 4);
    rtl.letterSpacing = 3;
    const PrTextPiece rtlPieces[] = {rtl};
    s.set(arabic, rtlPieces, PrTextDirection_Rtl);
    CHECK(s.width(0, 4) == doctest::Approx(joined));
}

TEST_CASE("a soft hyphen is a hyphenation opportunity, whose line ends with a hyphen") {
    Shaped s;
    // `hy` U+00AD `phen`.
    PrStringView text = "hy\xc2\xadphen";
    s.set(text, PrTextBreakStyle{.hyphens = PrTextHyphens_Manual});
    CHECK(s.hyphens() == Ends({4}));
    float hyphen = s.hyphenAdvance(4);
    CHECK(hyphen > 0);
    // The soft hyphen has no width, and a line that ends at it ends with the hyphen.
    CHECK(s.width(0, 4) == doctest::Approx(s.width(0, 2) + hyphen));
    CHECK(s.width(0, 8) == doctest::Approx(s.width(0, 2) + s.width(4, 8)));
    CHECK(s.ends(s.width(0, 4) + 0.5f) == Ends({4, 8}));
    // The line fits only with its hyphen. A line that may not end with a hyphen measures none there.
    CHECK(s.breakLine(0, s.width(0, 2) + 0.5f) == 4);
    CHECK(s.width(0, 4, nullptr, true) == doctest::Approx(s.width(0, 2)));
    // With hyphens none, a soft hyphen is no opportunity.
    s.set(text, PrTextBreakStyle{.hyphens = PrTextHyphens_None});
    CHECK(s.hyphens().count() == 0);
    CHECK(s.ends(s.width(0, 4) + 0.5f) == Ends({8}));
}

TEST_CASE("the opportunities of one piece share its hyphen, and each piece has its own") {
    // `hyphenation hyphenation`, hy-phen-ation twice, the second word in a piece whose hyphenate character is `=`.
    Shaped s;
    PrStringView text = "hyphenation hyphenation";
    PrTextPiece pieces[] = {
        s.piece(0, 12, PrTextBreakStyle{.hyphens = PrTextHyphens_Auto}),
        s.piece(12, 23, PrTextBreakStyle{.hyphens = PrTextHyphens_Auto}),
    };
    pieces[0].font = s.english;
    pieces[1].font = s.english;
    pieces[1].hyphen = "=";
    s.set(text, pieces);
    REQUIRE(s.hyphens() == Ends({2, 6, 14, 18}));
    PrTextShapingInfo info = prTextShapingInfo(s.shaping);
    CHECK(prTextShapingHyphenAt(&info, 2) == prTextShapingHyphenAt(&info, 6));
    CHECK(prTextShapingHyphenAt(&info, 14) == prTextShapingHyphenAt(&info, 18));
    CHECK(prTextShapingHyphenAt(&info, 6) != prTextShapingHyphenAt(&info, 14));
}

TEST_CASE("text whose hyphens are auto hyphenates by the rules of its font's locale") {
    Shaped s;
    s.setEnglish("hyphenation", PrTextHyphens_Manual);
    float plain = s.width(0, 6);
    s.setEnglish("hyphenation", PrTextHyphens_Auto);
    CHECK(s.hyphens() == Ends({2, 6}));
    // The line that ends at an opportunity is its text and the hyphen.
    CHECK(s.width(0, 6) == doctest::Approx(plain + s.hyphenAdvance(6)));
    CHECK(s.ends(s.width(0, 6) + 0.5f) == Ends({6, 11}));
    // Manual hyphens and text with no language hyphenate only at soft hyphens.
    s.setEnglish("hyphenation", PrTextHyphens_Manual);
    CHECK(s.hyphens().count() == 0);
    s.set("hyphenation", PrTextBreakStyle{.hyphens = PrTextHyphens_Auto});
    CHECK(s.hyphens().count() == 0);
    // A word with a soft hyphen hyphenates there alone.
    s.setEnglish("hyphen\xc2\xad" "ation", PrTextHyphens_Auto);
    CHECK(s.hyphens() == Ends({8}));
}

TEST_CASE("a piece's hyphen limits keep short words and the ends of words whole") {
    Shaped s;
    s.setEnglish("hyphenation", PrTextHyphens_Auto, [](PrTextPiece& piece) { piece.hyphenLimits.word = 12; });
    CHECK(s.hyphens().count() == 0);
    s.setEnglish("hyphenation", PrTextHyphens_Auto, [](PrTextPiece& piece) { piece.hyphenLimits.before = 3; });
    CHECK(s.hyphens() == Ends({6}));
    s.setEnglish("hyphenation", PrTextHyphens_Auto, [](PrTextPiece& piece) { piece.hyphenLimits.after = 6; });
    CHECK(s.hyphens() == Ends({2}));
}

TEST_CASE("a piece's hyphen is the text that ends a line at its hyphenation opportunities") {
    Shaped s;
    s.setEnglish("hyphenation", PrTextHyphens_Auto);
    float own = s.hyphenAdvance(6);
    s.setEnglish("hyphenation", PrTextHyphens_Auto, [](PrTextPiece& piece) { piece.hyphen = "=="; });
    float doubled = s.hyphenAdvance(6);
    CHECK(doubled > own);
    s.setEnglish("hyphenation", PrTextHyphens_Manual);
    float plain = s.width(0, 6);
    s.setEnglish("hyphenation", PrTextHyphens_Auto, [](PrTextPiece& piece) { piece.hyphen = "=="; });
    CHECK(s.width(0, 6) == doctest::Approx(plain + doubled));
    s.setEnglish("hyphenation", PrTextHyphens_Auto, [](PrTextPiece& piece) { piece.hyphen = ""; });
    CHECK(s.hyphenAdvance(6) == 0);
}

TEST_CASE("each grapheme cluster of a hyphen is set in the text's face if it has the cluster, or else in its own") {
    // Noto Sans has `x` and no U+0640 ARABIC TATWEEL, and Noto Sans Arabic has U+0640 and no `x`.
    Shaped s;
    auto check = [&](PrStringView hyphen, uint32_t faces) {
        CAPTURE(hyphen);
        s.setEnglish("hyphenation", PrTextHyphens_Auto, [&](PrTextPiece& piece) { piece.hyphen = hyphen; });
        PrTextShapingInfo info = prTextShapingInfo(s.shaping);
        const PrTextShapedHyphen* found = prTextShapingHyphenAt(&info, 6);
        REQUIRE(found != nullptr);
        CHECK(found->faceEnd - found->faceStart == faces);
        uint32_t own = info.runs[found->run].item.face;
        CHECK(info.hyphenFaces[found->faceStart].face == own);
        for (uint32_t j = found->faceStart + 1; j < found->faceEnd; ++j)
            CHECK(info.hyphenFaces[j].face != info.hyphenFaces[j - 1].face);
        CHECK(info.hyphenFaces[found->faceEnd - 1].glyphEnd == found->glyphEnd);
        float advance = 0;
        for (uint32_t g = found->glyphStart; g < found->glyphEnd; ++g) {
            CHECK(info.hyphenGlyphs[g].id != 0);
            advance += info.hyphenGlyphs[g].advance;
        }
        CHECK(found->advance == doctest::Approx(advance));
    };
    check("xx", 1);
    check("x\u0640", 2);
    check("x\u0640x", 3);
    check("x\u0640\u0640x", 3);
}

TEST_CASE("a line breaks at a hyphenation opportunity only as the host allows") {
    Shaped s;
    // `a hyphenation`: a space after `a`, and hyphens after `hy` and `phen`.
    s.setEnglish("a hyphenation", PrTextHyphens_Auto);
    float width = s.width(0, 8) + 0.5f;
    CHECK(s.breakLine(0, width) == 8);
    // Lines that already end in hyphens, or a line that would leave less than its zone unfilled, break at the space.
    CHECK(s.breakLine(0, width, true) == 2);
    CHECK(s.breakLine(0, width, false, width) == 2);
    CHECK(s.breakLine(0, width, false, 0.5f) == 8);
    // A word that may not hyphenate and fits on no line overflows it whole.
    CHECK(s.breakLine(2, s.width(2, 4) + 0.5f, true) == 13);
    CHECK(s.breakLine(2, s.width(2, 4) + 0.5f) == 4);
}

TEST_CASE("the min-content width breaks at each hyphenation opportunity, with its hyphen") {
    Shaped s;
    s.setEnglish("hyphenation", PrTextHyphens_Auto);
    PrTextIntrinsic sizes = prTextShapingIntrinsic(s.shaping, 0, 11, nullptr, nullptr);
    float widest = s.width(0, 2);
    if (s.width(2, 6) > widest)
        widest = s.width(2, 6);
    if (s.width(6, 11) > widest)
        widest = s.width(6, 11);
    CHECK(sizes.minContent == doctest::Approx(widest));
    CHECK(sizes.maxContent == doctest::Approx(s.width(0, 11)));
}
