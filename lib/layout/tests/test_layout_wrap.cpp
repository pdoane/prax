// Tests text-wrap-style: the breaks that balance and pretty choose for the lines of a paragraph
// (css-text-4/#text-wrap-style).

#include "layout/tests/layout_fixture.h"

namespace pr_impl {

namespace {

// Returns an Ahem font of `size` px on lines of `lineHeight` px, wrapped in `style`. Every glyph is a square of `size`.
PrLayoutFontStyle ahem(Fixture& f, PrLayoutTextWrapStyle style, float size = 10, float lineHeight = 10) {
    const PrFontFamily families[] = {f.family("Ahem.ttf", "Ahem")};
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    font.font = textFontOf(size, families);
    font.lineHeight = prLayoutLineHeightPx(lineHeight);
    font.textWrapStyle = style;
    return font;
}

// Returns the widths of the lines that a block of `width` px styled by `font` paints for `text`, from the top.
Array<double> widthsOf(Fixture& f, const PrLayoutFontStyle& font, PrStringView text, float width) {
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(), nullptr, nullptr, &font);
    f.text(root, text);
    f.layout(px(width, 600));
    CHECK(verified(f.tree));
    Array<double> widths;
    for (const PaintedLine& line : paintedLines(f.tree, font))
        widths.push(line.width);
    return widths;
}

// Returns the widths of the lines of `text` in a block of `width` px, in Ahem of 10px wrapped in `style`.
Array<double> widthsOf(PrLayoutTextWrapStyle style, PrStringView text, float width) {
    Fixture f;
    return widthsOf(f, ahem(f, style), text, width);
}

using Widths = Array<double>;

// Returns the widths `items`, in px.
template <uint32_t N>
Widths widths(const double (&items)[N]) {
    return Widths(items);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("balance evens out the lines of a paragraph, keeping their number") {
    PrStringView text = "one two three four five six";
    CHECK(widthsOf(PrLayoutTextWrapStyle_Auto, text, 200) == widths({180, 80}));
    CHECK(widthsOf(PrLayoutTextWrapStyle_Balance, text, 200) == widths({130, 130}));

    // Auto makes two full lines and `kk`. Balance breaks in the least width that keeps three lines, 110px, where the
    // earlier lines take what fits.
    PrStringView pairs = "aa bb cc dd ee ff gg hh ii jj kk";
    CHECK(widthsOf(PrLayoutTextWrapStyle_Auto, pairs, 140) == widths({140, 140, 20}));
    CHECK(widthsOf(PrLayoutTextWrapStyle_Balance, pairs, 140) == widths({110, 110, 80}));

    // One line, and a paragraph whose lines balance as auto breaks them, stay as they are.
    CHECK(widthsOf(PrLayoutTextWrapStyle_Balance, "one two", 200) == widths({70}));
    CHECK(widthsOf(PrLayoutTextWrapStyle_Balance, "aaaa bbbb", 40) == widths({40, 40}));
}

TEST_CASE("balance balances each group of lines between forced breaks alone") {
    Fixture f;
    PrLayoutFontStyle font = ahem(f, PrLayoutTextWrapStyle_Balance);
    font.whiteSpaceCollapse = PrLayoutWhiteSpaceCollapse_PreserveBreaks;
    // `seven eight nine ten eleven` breaks as `seven eight nine ten` and `eleven` in 200px, and balances in 150px.
    CHECK(widthsOf(f, font, "one two three four five six\nseven eight nine ten eleven", 200) == widths({130, 130, 110, 150}));
}

TEST_CASE("balance leaves a paragraph of more than ten lines as auto breaks it") {
    // Words of 150px, each alone on a line of 200px, then `one two three four five six`. Auto puts `one` beside the
    // last long word, then `two three four five`, then `six`. Balance breaks in 150px: `one two three` and `four five
    // six`, as many lines.
    auto text = [](uint32_t words) {
        String text;
        for (uint32_t i = 0; i < words; ++i)
            text.append("aaaaaaaaaaaaaaa ");
        text.append("one two three four five six");
        return text;
    };
    Widths ten = widthsOf(PrLayoutTextWrapStyle_Balance, text(8), 200);
    REQUIRE(ten.count() == 10);
    CHECK(ten[8] == 130);
    CHECK(ten[9] == 130);
    Widths eleven = widthsOf(PrLayoutTextWrapStyle_Balance, text(9), 200);
    REQUIRE(eleven.count() == 11);
    CHECK(eleven[9] == 190);
    CHECK(eleven[10] == 30);
}

TEST_CASE("balance breaks the indented first line in the room the indent leaves") {
    // In 100px with an indent of 50px, auto breaks `01 34`, `6 89 12 3`, `56`. Narrowed by 30px, `01` fills the first
    // line, and the others take seven letters each.
    Fixture f;
    PrLayoutFontStyle font = ahem(f, PrLayoutTextWrapStyle_Balance);
    font.textIndent = prLayoutLengthPx(50);
    CHECK(widthsOf(f, font, "\n  01\n  34 6 89\n  12 3 56\n", 100) == widths({20, 70, 70}));
}

TEST_CASE("balance breaks the lines beside a float in the room the float leaves them") {
    // css/css-text/white-space/text-wrap-balance-float-001.html: Ahem at 20px on 30px lines, 470px wide, beside a float
    // 140px wide and 56px tall, which the first two lines are beside. Auto breaks `abc de fg hij`, `klm nop qrst uvw`,
    // `xyz!`. Balance narrows every line by 130px.
    Fixture f;
    PrLayoutFontStyle font = ahem(f, PrLayoutTextWrapStyle_Balance, 20, 30);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(), nullptr, nullptr, &font);
    PrLayoutBoxStyle floating = block(56);
    floating.width = prLayoutLengthPx(140);
    floating.floating = PrLayoutFloat_Left;
    f.element(root, floating, nullptr, nullptr, &font);
    f.text(root, "abc de fg hij klm nop qrst uvw xyz!");
    f.layout(px(470, 600));
    CHECK(verified(f.tree));
    Array<PaintedLine> lines = paintedLines(f.tree, font);
    REQUIRE(lines.count() == 3);
    CHECK(lines[0].left == 140);
    CHECK(lines[0].width == 180);
    CHECK(lines[1].left == 140);
    CHECK(lines[1].width == 140);
    CHECK(lines[2].left == 0);
    CHECK(lines[2].width == 340);
}

TEST_CASE("balance takes back the floats that planning placed, and places each once") {
    // css/css-text/white-space/text-wrap-balance-float-003.html: the float comes after `abc de`, on the first line.
    Fixture f;
    PrLayoutFontStyle font = ahem(f, PrLayoutTextWrapStyle_Balance, 20, 30);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(), nullptr, nullptr, &font);
    f.text(root, "abc de");
    PrLayoutBoxStyle floating = block(56);
    floating.width = prLayoutLengthPx(140);
    floating.floating = PrLayoutFloat_Left;
    PrLayoutNode box = f.element(root, floating, nullptr, nullptr, &font);
    f.text(root, " fg hij klm nop qrst uvw xyz!");
    f.layout(px(470, 600));
    CHECK(verified(f.tree));
    PrRect bounds = f.bounds(box);
    CHECK(bounds.left == 0);
    CHECK(bounds.top == 0);
    Array<PaintedLine> lines = paintedLines(f.tree, font);
    REQUIRE(lines.count() == 3);
    CHECK(lines[0].left == 140);
    CHECK(lines[2].left == 0);
}

TEST_CASE("balance applies to the first formatted line set in records of its own") {
    // The first line is set at 20px, twice the size of the rest. Auto breaks `aa bb`, 100px, then `cc dd ee ff gg` and
    // `hh ii` in 140px. Balance narrows every line by 30px, which the first line, in its own records, still holds.
    Fixture f;
    PrLayoutFontStyle font = ahem(f, PrLayoutTextWrapStyle_Balance);
    PrLayoutFontStyle big = ahem(f, PrLayoutTextWrapStyle_Balance, 20, 20);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(), nullptr, nullptr, &font);
    prLayoutNodeSetFirstLineStyle(f.tree, root, f.style(block(), nullptr, nullptr, &big));
    f.text(root, "aa bb cc dd ee ff gg hh ii");
    f.layout(px(140, 600));
    CHECK(verified(f.tree));
    Array<PaintedLine> lines = paintedLines(f.tree, font);
    REQUIRE(lines.count() == 3);
    CHECK(lines[0].width == 100);
    CHECK(lines[1].width == 110);
    CHECK(lines[2].width == 80);
}

TEST_CASE("pretty gives a short last line a word from the line before") {
    PrStringView text = "a cat sat on it today";
    CHECK(widthsOf(PrLayoutTextWrapStyle_Auto, text, 160) == widths({150, 50}));
    CHECK(widthsOf(PrLayoutTextWrapStyle_Pretty, text, 160) == widths({120, 80}));

    // A last line a third of its line or longer is not short.
    CHECK(widthsOf(PrLayoutTextWrapStyle_Pretty, text, 150) == widths({150, 50}));

    // Moving `the` down would leave it as short, alone on the line before: the specification's example.
    PrStringView river = "Circumnavigating the Mississippi river";
    CHECK(widthsOf(PrLayoutTextWrapStyle_Pretty, river, 170) == widths({160, 150, 50}));
}

TEST_CASE("pretty rebreaks only the last four lines of a paragraph") {
    // Six lines of `aaaa bbbb` in 90px, then `c`: the first three lines stay full, and the last takes `bbbb`.
    String text;
    for (uint32_t i = 0; i < 6; ++i)
        text.append("aaaa bbbb ");
    text.append("c");
    Widths widths = widthsOf(PrLayoutTextWrapStyle_Pretty, text, 90);
    REQUIRE(widths.count() == 7);
    CHECK(widths[0] == 90);
    CHECK(widths[1] == 90);
    CHECK(widths[2] == 90);
    CHECK(widths[6] == 60);
}

TEST_CASE("a line that pretty ends at a hyphenation opportunity fits with its hyphen") {
    // `a bb`, a soft hyphen, `bb c` in 40px: auto breaks `a`, `bbbb`, `c`. Ending the first line at the soft hyphen
    // fits its letters but not its hyphen; pretty ends the second line there instead, and `bb c` ends the paragraph.
    PrStringView text = "a bb\u00ADbb c";
    CHECK(widthsOf(PrLayoutTextWrapStyle_Auto, text, 40) == widths({10, 40, 10}));
    CHECK(widthsOf(PrLayoutTextWrapStyle_Pretty, text, 40) == widths({10, 30, 40}));
}

TEST_CASE("balance and pretty end a line in a hyphen only as the hyphenation limits allow it") {
    // Returns the widths of the lines of `text` in a block of `width` px, in Ahem of 10px wrapped in `style`, with the
    // hyphenation limits that `limit` sets.
    auto limited = [](PrLayoutTextWrapStyle style, PrStringView text, float width, auto limit) {
        Fixture f;
        PrLayoutFontStyle font = ahem(f, style);
        limit(font);
        return widthsOf(f, font, text, width);
    };
    auto none = [](PrLayoutFontStyle&) {};

    // css-text-4/#propdef-hyphenate-limit-last: the last full line of the block may not end in a hyphen. Balance may
    // not end the first of two lines at the soft hyphen, and pretty the second of three.
    auto last = [](PrLayoutFontStyle& font) { font.hyphenateLimitLast = PrLayoutHyphenateLast_Always; };
    PrStringView pair = "aaaa bb\u00ADcc dddd";
    CHECK(limited(PrLayoutTextWrapStyle_Balance, pair, 100, none) == widths({80, 70}));
    CHECK(limited(PrLayoutTextWrapStyle_Balance, pair, 100, last) == widths({90, 40}));
    PrStringView text = "a bb\u00ADbb c";
    CHECK(limited(PrLayoutTextWrapStyle_Pretty, text, 40, last) == widths({10, 40, 10}));

    // css-text-4/#propdef-hyphenate-limit-zone: a line ends in a hyphen only if, without it, it would leave more than
    // the zone unfilled. `bbbb` fills the second line, so it may not end at the soft hyphen.
    auto zone = [](PrLayoutFontStyle& font) { font.hyphenateLimitZone = prLayoutLengthPx(10); };
    CHECK(limited(PrLayoutTextWrapStyle_Pretty, text, 40, zone) == widths({10, 40, 10}));
    // Balance: every narrowing that ends the first line at the soft hyphen fits `aaaa` there, which leaves no more than
    // 50px unfilled, so it ends the first line before the soft hyphen.
    auto wide = [](PrLayoutFontStyle& font) { font.hyphenateLimitZone = prLayoutLengthPx(50); };
    CHECK(limited(PrLayoutTextWrapStyle_Balance, pair, 100, wide) == widths({90, 40}));

    // css-text-4/#propdef-hyphenate-limit-lines: in 70px, auto breaks `aaaa`, `bbbbb`, `cc`. Unlimited, pretty ends the
    // first two lines in hyphens, `aa-` and `aa bbb-`. With one hyphenated line in a row, it ends only the second in
    // one.
    auto one = [](PrLayoutFontStyle& font) { font.hyphenateLimitLines = 1; };
    PrStringView runs = "aa\u00ADaa bbb\u00ADbb cc";
    CHECK(limited(PrLayoutTextWrapStyle_Pretty, runs, 70, none) == widths({30, 70, 50}));
    CHECK(limited(PrLayoutTextWrapStyle_Pretty, runs, 70, one) == widths({40, 40, 50}));
}
