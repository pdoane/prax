// Tests line clamping: the content of a block container whose continue is not normal, up to its clamp point, and the
// block overflow ellipsis that ends the line before it (css-overflow-4/#line-clamp).

#include "layout/tests/layout_fixture.h"

namespace pr_impl {

namespace {

// Returns an Ahem font of 10px on lines of 10px, wrapped in `style`. Every glyph is a square of 10px.
PrLayoutFontStyle ahem(Fixture& f, PrLayoutTextWrapStyle style = PrLayoutTextWrapStyle_Auto) {
    const PrFontFamily families[] = {f.family("Ahem.ttf", "Ahem")};
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    font.font = textFontOf(10, families);
    font.lineHeight = prLayoutLineHeightPx(10);
    font.textWrapStyle = style;
    return font;
}

// Returns a block of `width` px whose continue is `mode`, after `lines` lines if that is not 0.
PrLayoutBoxStyle clamped(float width, PrLayoutContinue mode, uint16_t lines) {
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(width);
    box.continueMode = mode;
    box.maxLines = lines;
    return box;
}

// Returns the widths of the lines that the tree paints in `font`, from the top.
Array<double> widthsOf(PrLayoutTree* tree, const PrLayoutFontStyle& font) {
    Array<double> widths;
    for (const PaintedLine& line : paintedLines(tree, font))
        widths.push(line.width);
    return widths;
}

// Creates an element under `parent` styled by `box`, `font` and the fragmentation values `fragmentation`.
PrLayoutNode fragmented(Fixture& f, PrLayoutNode parent, const PrLayoutBoxStyle& box, const PrLayoutFontStyle& font,
        const PrLayoutFragmentationStyle& fragmentation) {
    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
    record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(f.tree, &font);
    record.groups[PrLayoutGroup_Table] = fragmentationGroup(f.tree, fragmentation);
    return prLayoutNodeCreateElement(f.tree, parent, prLayoutStyleIntern(f.tree, &record));
}

// Returns the glyphs that the tree paints in `font`, but its spaces.
Array<DrawnGlyph> glyphsOf(PrLayoutTree* tree, const PrLayoutFontStyle& font) {
    uint16_t space = prFontCodePointGlyph(prTextFontMatchedFont(font.font, 0), ' ');
    Array<DrawnGlyph> glyphs;
    for (const DrawnGlyph& glyph : drawnGlyphs(tree))
        if (glyph.id != space)
            glyphs.push(glyph);
    return glyphs;
}

using Widths = Array<double>;

// Returns the widths `items`, in px.
template <uint32_t N>
Widths widths(const double (&items)[N]) {
    return Widths(items);
}

// Builds a line-clamp container of one line at 20, 0, with 10px of padding below, which clips its content if `clips`,
// holding a green float of 20 by 40 that reaches 10px past its inline-start edge, then three lines. The float is the
// container's child, or a child of a block in its flow if `nested`, and paints whole if `layer`. Returns the float.
PrLayoutNode clippedFloat(Fixture& f, PrLayoutNode root, const PrLayoutFontStyle& font, bool nested, bool layer, bool clips) {
    PrLayoutBoxStyle container = clamped(50, PrLayoutContinue_Collapse, 1);
    container.margin[PrRectSide_Left] = prLayoutLengthPx(20);
    container.padding[PrRectSide_Bottom] = prLayoutLengthPx(10);
    if (clips) {
        container.overflowX = PrLayoutOverflow_Clip;
        container.overflowY = PrLayoutOverflow_Clip;
    }
    PrLayoutNode box = f.element(root, container, nullptr, nullptr, &font);
    PrLayoutNode holder = nested ? f.element(box, block(), nullptr, nullptr, &font) : box;
    PrLayoutBoxStyle floating = block(40);
    floating.width = prLayoutLengthPx(20);
    floating.floating = PrLayoutFloat_Left;
    floating.margin[PrRectSide_Left] = prLayoutLengthPx(-10);
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutEffectStyle effects = prLayoutEffectStyleDefault();
    effects.layer = layer;
    PrLayoutNode floated = f.element(holder, floating, &green, &effects);
    f.text(holder, "aa bb cc");
    return floated;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("max-lines shows the lines before the clamp point, which size the container") {
    // `aa bb`, `cc dd` and `ee ff` in 50px.
    const PrLayoutContinue modes[] = {PrLayoutContinue_Normal, PrLayoutContinue_Collapse, PrLayoutContinue_Discard};
    for (PrLayoutContinue mode : modes) {
        Fixture f;
        PrLayoutFontStyle font = ahem(f);
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
        PrLayoutNode box = f.element(root, clamped(50, mode, 2), nullptr, nullptr, &font);
        f.text(box, "aa bb cc dd ee ff");
        f.layout(px(200, 200));
        CHECK(verified(f.tree));
        bool clamps = mode != PrLayoutContinue_Normal;
        CHECK(widthsOf(f.tree, font) == (clamps ? widths({50, 50}) : widths({50, 50, 50})));
        CHECK(prRectHeight(f.bounds(box)) == (clamps ? 20 : 30));
    }
}

TEST_CASE("a line-clamp container with no max-lines and no auto limit lays out all of its content") {
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 0), nullptr, nullptr, &font);
    f.text(box, "aa bb cc dd ee ff");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(widthsOf(f.tree, font).count() == 3);
    CHECK(prRectHeight(f.bounds(box)) == 30);
}

TEST_CASE("the line before the clamp point ends with the block overflow ellipsis, in the room it leaves") {
    // The ellipsis is `zz`, 20px. `cc dd` leaves it no room in 50px, so the line ends after `cc`, and the ellipsis
    // follows `cc` past the space that hangs.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 2), nullptr, nullptr, &font);
    f.text(box, "aa bb cc dd ee ff");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(widthsOf(f.tree, font) == widths({50, 40}));
    CHECK(prRectHeight(f.bounds(box)) == 20);
}

TEST_CASE("preserved white space that hangs at the end of the ellipsis line takes no room from the ellipsis") {
    // `aa` and the four spaces after it, which hang, make the first line. `aa` leaves room for `zz`.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.whiteSpaceCollapse = PrLayoutWhiteSpaceCollapse_Preserve;
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 1), nullptr, nullptr, &font);
    f.text(box, "aa    bb");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    Array<PaintedLine> lines = paintedLines(f.tree, font);
    REQUIRE(lines.count() == 1);
    CHECK(lines[0].left == 0);
    CHECK(lines[0].width == 40);
}

TEST_CASE("the ellipsis displaces a line's content down to a soft wrap opportunity at its start") {
    // Beside a float of 10px, `aaaa` fits in the 40px left, but not with `zz`. A space before it, which collapses away,
    // leaves an opportunity at the line's start, down to which the ellipsis displaces all of `aaaa`. With none, it
    // displaces as many characters as it must, and the line shows `aa`.
    for (int variant = 0; variant < 2; ++variant) {
        bool space = variant == 0;
        CAPTURE(space);
        Fixture f;
        PrLayoutFontStyle font = ahem(f);
        font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
        PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 1), nullptr, nullptr, &font);
        PrLayoutBoxStyle floating = block(10);
        floating.width = prLayoutLengthPx(10);
        floating.floating = PrLayoutFloat_Left;
        f.element(box, floating);
        f.text(box, space ? " aaaa bb" : "aaaa bb");
        f.layout(px(200, 200));
        CHECK(verified(f.tree));
        Array<PaintedLine> lines = paintedLines(f.tree, font);
        REQUIRE(lines.count() == 1);
        CHECK(lines[0].left == 10);
        CHECK(lines[0].width == (space ? 20 : 40));
    }
}

TEST_CASE("the ellipsis line stays beside a float if the ellipsis fits there, rather than moving below it") {
    // `bbbb` does not fit in the 20px beside the float, and would move below it, but `zz` alone does, so the second
    // line stays beside the float and shows only the ellipsis. Past the clamp point, the float is clipped.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 2), nullptr, nullptr, &font);
    f.text(box, "aa ");
    PrLayoutBoxStyle floating = block(30);
    floating.width = prLayoutLengthPx(30);
    floating.floating = PrLayoutFloat_Left;
    f.element(box, floating);
    f.text(box, "bbbb cc");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    Array<PaintedLine> lines = paintedLines(f.tree, font);
    REQUIRE(lines.count() == 2);
    CHECK(lines[0].left == 30);
    CHECK(lines[0].width == 20);
    CHECK(lines[1].left == 30);
    CHECK(lines[1].width == 20);
    CHECK(prRectHeight(f.bounds(box)) == 20);
}

TEST_CASE("the line before the clamp point ends with the ellipsis even if it shows no text") {
    // Two inline-blocks of 30px, a line each: the ellipsis follows the first, which it reaches when hit.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 1), nullptr, nullptr, &font);
    PrLayoutBoxStyle atomic = block(10);
    atomic.display = PrLayoutDisplay_InlineBlock;
    atomic.width = prLayoutLengthPx(30);
    PrLayoutNode first = f.element(box, atomic);
    f.text(box, " ");
    f.element(box, atomic);
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    Array<PaintedLine> lines = paintedLines(f.tree, font);
    REQUIRE(lines.count() == 1);
    CHECK(lines[0].left == 30);
    CHECK(lines[0].width == 20);
    CHECK(f.hit(PrVec2{40, 5}) == first);
}

TEST_CASE("a line whose soft wrap opportunities leave the ellipsis no room ends with it after the characters that do") {
    // `aaaaa` fills 50px and has no soft wrap opportunity, so the ellipsis `zz` follows `aaa`
    // (css-overflow-4/#block-ellipsis).
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 1), nullptr, nullptr, &font);
    f.text(box, "aaaaa bb");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    uint16_t a = prFontCodePointGlyph(prTextFontMatchedFont(font.font, 0), 'a');
    uint16_t z = prFontCodePointGlyph(prTextFontMatchedFont(font.font, 0), 'z');
    Array<DrawnGlyph> glyphs = glyphsOf(f.tree, font);
    REQUIRE(glyphs.count() == 5);
    for (uint32_t i = 0; i < 5; ++i)
        CHECK(glyphs[i].id == (i < 3 ? a : z));
    CHECK(prRectHeight(f.bounds(box)) == 10);
}

TEST_CASE("the ellipsis follows the hyphen of a hyphenation opportunity that leaves it room, and no other") {
    // `aaa`, a soft hyphen and `bbbbbb`: the first line ends at the soft hyphen, with its hyphen. In 60px, `aaa-`
    // leaves room for the ellipsis `zz`. In 50px it does not, and the line is cut after `aaa`, a character unit and not
    // a hyphenation, so it has no hyphen (css-overflow-4/#block-ellipsis).
    const float sizes[] = {60, 50};
    for (float size : sizes) {
        Fixture f;
        PrLayoutFontStyle font = ahem(f);
        font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
        PrLayoutNode box = f.element(root, clamped(size, PrLayoutContinue_Collapse, 1), nullptr, nullptr, &font);
        f.text(box, "aaa\xC2\xAD" "bbbbbb");
        f.layout(px(200, 200));
        CHECK(verified(f.tree));
        CHECK(glyphsOf(f.tree, font).count() == (size == 60 ? 6 : 5));
    }
}

TEST_CASE("a line whose content all leaves the ellipsis no room holds the ellipsis and a strut") {
    // An inline-block 50px wide and 30px tall fills each line. The ellipsis displaces the first, and the line is as
    // tall as the strut (css-overflow-4/#block-ellipsis).
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 1), nullptr, nullptr, &font);
    PrLayoutBoxStyle atomic = block(30);
    atomic.display = PrLayoutDisplay_InlineBlock;
    atomic.width = prLayoutLengthPx(50);
    f.element(box, atomic);
    f.text(box, " ");
    f.element(box, atomic);
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    Array<PaintedLine> lines = paintedLines(f.tree, font);
    REQUIRE(lines.count() == 1);
    CHECK(lines[0].left == 0);
    CHECK(lines[0].width == 20);
    CHECK(prRectHeight(f.bounds(box)) == 10);
}

TEST_CASE("auto clamps at the last opportunity at which the content fits the container's block size") {
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle style = clamped(50, PrLayoutContinue_Collapse, 0);
    style.maxLinesAuto = 1;
    style.height = prLayoutLengthPx(25);
    PrLayoutNode box = f.element(root, style, nullptr, nullptr, &font);
    f.text(box, "aa bb cc dd ee ff");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(widthsOf(f.tree, font) == widths({50, 50}));
    CHECK(prRectHeight(f.bounds(box)) == 25);
}

TEST_CASE("auto measures a clamp opportunity by the size of the boxes around it, not by what overflows them") {
    // A container that allows 40px: four lines, a block of no height whose two lines overflow it, and a line past it.
    // The block ends at 40px, so the content fits through its lines, and the clamp point is after it.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    font.whiteSpaceCollapse = PrLayoutWhiteSpaceCollapse_Preserve;
    font.textWrapMode = PrLayoutTextWrapMode_Nowrap;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle style = clamped(50, PrLayoutContinue_Collapse, 0);
    style.maxLinesAuto = 1;
    style.maxHeight = prLayoutLengthPx(40);
    PrLayoutNode box = f.element(root, style, nullptr, nullptr, &font);
    f.text(f.element(box, block(), nullptr, nullptr, &font), "aa\nbb\ncc\ndd");
    PrLayoutNode empty = f.element(box, block(0), nullptr, nullptr, &font);
    f.text(empty, "ee\nff");
    f.text(f.element(box, block(), nullptr, nullptr, &font), "gg");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(widthsOf(f.tree, font) == widths({20, 20, 20, 20, 20, 40}));
    CHECK(prRectHeight(f.bounds(box)) == 40);
}

TEST_CASE("auto measures a clamp opportunity by the size of the boxes around it in a vertical writing mode") {
    // In vertical-lr, a container that allows 40px along the x axis: four lines, a block of no width whose two lines
    // overflow it, and a line past it. The block ends at 40px, so the clamp point is after it.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.writingMode = PrLayoutWritingMode_VerticalLr;
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    font.whiteSpaceCollapse = PrLayoutWhiteSpaceCollapse_Preserve;
    font.textWrapMode = PrLayoutTextWrapMode_Nowrap;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle style = block();
    style.height = prLayoutLengthPx(50);
    style.continueMode = PrLayoutContinue_Collapse;
    style.maxLinesAuto = 1;
    style.maxWidth = prLayoutLengthPx(40);
    PrLayoutNode box = f.element(root, style, nullptr, nullptr, &font);
    f.text(f.element(box, block(), nullptr, nullptr, &font), "aa\nbb\ncc\ndd");
    PrLayoutBoxStyle empty = block();
    empty.width = prLayoutLengthPx(0);
    PrLayoutNode overflowing = f.element(box, empty, nullptr, nullptr, &font);
    f.text(overflowing, "ee\nff");
    PrLayoutNode last = f.element(box, block(), nullptr, nullptr, &font);
    f.text(last, "gg");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(prRectWidth(f.bounds(box)) == 40);
    CHECK(prRectHeight(f.bounds(overflowing)) == 50);
    CHECK(prRectHeight(f.bounds(last)) == 0);
}

TEST_CASE("auto clamps no content whose lines overflow only a box that ends where the container allows") {
    // A container that allows 40px: four lines, then a block of no height whose line overflows it. The content ends at
    // 40px, so nothing is clamped, and no line ends with the ellipsis.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    font.whiteSpaceCollapse = PrLayoutWhiteSpaceCollapse_Preserve;
    font.textWrapMode = PrLayoutTextWrapMode_Nowrap;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle style = clamped(50, PrLayoutContinue_Collapse, 0);
    style.maxLinesAuto = 1;
    style.maxHeight = prLayoutLengthPx(40);
    PrLayoutNode box = f.element(root, style, nullptr, nullptr, &font);
    f.text(f.element(box, block(), nullptr, nullptr, &font), "aa\nbb\ncc\ndd");
    f.text(f.element(box, block(0), nullptr, nullptr, &font), "ee");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(widthsOf(f.tree, font) == widths({20, 20, 20, 20, 20}));
    CHECK(prRectHeight(f.bounds(box)) == 40);
}

TEST_CASE("auto puts the clamp point before a box whose own size would not fit, though its lines would") {
    // A container that allows 60px: four lines, then a block whose two lines fit, but which is 30px tall, by its height
    // or by its minimum, so that it would end at 70px.
    const bool minimums[] = {false, true};
    for (bool minimum : minimums) {
        CAPTURE(minimum);
        Fixture f;
        PrLayoutFontStyle font = ahem(f);
        font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
        font.whiteSpaceCollapse = PrLayoutWhiteSpaceCollapse_Preserve;
        font.textWrapMode = PrLayoutTextWrapMode_Nowrap;
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
        PrLayoutBoxStyle style = clamped(50, PrLayoutContinue_Collapse, 0);
        style.maxLinesAuto = 1;
        style.maxHeight = prLayoutLengthPx(60);
        PrLayoutNode box = f.element(root, style, nullptr, nullptr, &font);
        f.text(f.element(box, block(), nullptr, nullptr, &font), "aa\nbb\ncc\ndd");
        PrLayoutBoxStyle tall = block();
        if (minimum)
            tall.minHeight = prLayoutLengthPx(30);
        else
            tall.height = prLayoutLengthPx(30);
        f.text(f.element(box, tall, nullptr, nullptr, &font), "ee\nff");
        f.layout(px(200, 200));
        CHECK(verified(f.tree));
        CHECK(widthsOf(f.tree, font) == widths({20, 20, 20, 40}));
        CHECK(prRectHeight(f.bounds(box)) == 40);
    }
}

TEST_CASE("auto counts the content of a box with a maximum only as far as the maximum") {
    // A container that allows 40px holds a block of at most 35px with four lines, and a line after it. The block ends
    // at 35px, so the clamp point is after it, though its last line ends at 40px.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    font.whiteSpaceCollapse = PrLayoutWhiteSpaceCollapse_Preserve;
    font.textWrapMode = PrLayoutTextWrapMode_Nowrap;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle style = clamped(50, PrLayoutContinue_Collapse, 0);
    style.maxLinesAuto = 1;
    style.maxHeight = prLayoutLengthPx(40);
    PrLayoutNode box = f.element(root, style, nullptr, nullptr, &font);
    PrLayoutBoxStyle limited = block();
    limited.maxHeight = prLayoutLengthPx(35);
    f.text(f.element(box, limited, nullptr, nullptr, &font), "aa\nbb\ncc\ndd");
    f.text(f.element(box, block(), nullptr, nullptr, &font), "ee");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(widthsOf(f.tree, font) == widths({20, 20, 20, 40}));
    CHECK(prRectHeight(f.bounds(box)) == 35);
}

TEST_CASE("the lines of the blocks in a line-clamp container count together toward max-lines") {
    // Each child has two lines. The clamp point is after the first line of the second, which ends with the ellipsis of
    // its own block container.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 3), nullptr, nullptr, &font);
    PrLayoutFontStyle child = font;
    child.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutNode first = f.element(box, block(), nullptr, nullptr, &child);
    f.text(first, "aa bb cc dd");
    PrLayoutNode second = f.element(box, block(), nullptr, nullptr, &child);
    f.text(second, "ee ff gg hh");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(widthsOf(f.tree, font) == widths({50, 50, 40}));
    CHECK(prRectHeight(f.bounds(box)) == 30);
    CHECK(prRectHeight(f.bounds(first)) == 20);
    CHECK(prRectHeight(f.bounds(second)) == 10);
}

TEST_CASE("balance balances only the lines before the clamp point") {
    // In 110px, auto breaks four, four and one of nine words. Balance alone narrows the lines to 80px, three words
    // each. Clamped after two lines, the lines it balances are full already.
    PrStringView text = "aa bb cc dd ee ff gg hh ii";
    {
        Fixture f;
        PrLayoutFontStyle font = ahem(f, PrLayoutTextWrapStyle_Balance);
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
        PrLayoutNode box = f.element(root, clamped(110, PrLayoutContinue_Normal, 0), nullptr, nullptr, &font);
        f.text(box, text);
        f.layout(px(200, 200));
        CHECK(widthsOf(f.tree, font) == widths({80, 80, 80}));
    }
    Fixture f;
    PrLayoutFontStyle font = ahem(f, PrLayoutTextWrapStyle_Balance);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(110, PrLayoutContinue_Collapse, 2), nullptr, nullptr, &font);
    f.text(box, text);
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(widthsOf(f.tree, font) == widths({110, 110}));
}

TEST_CASE("balance breaks the lines as stable to find the clamp point, and balances those before it") {
    // `1 2 3 4 5 6 7 8 9` in 90px, with `3`, `4` and `9` twice as large, and room for 30px. Stable breaks `1 2 3 4`,
    // 20px tall, and `5 6 7 8`, which ends with the ellipsis `zz` at the clamp point. Balancing them moves nothing.
    // Balanced first, the lines would be `1 2 3`, `4 5 6` and `7 8 9`, and only the first would fit
    // (css-overflow-4/#continue).
    Fixture f;
    PrLayoutFontStyle font = ahem(f, PrLayoutTextWrapStyle_Balance);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutFontStyle large = font;
    const PrFontFamily families[] = {f.family("Ahem.ttf", "Ahem")};
    large.font = textFontOf(20, families);
    large.lineHeight = prLayoutLineHeightPx(20);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle style = clamped(90, PrLayoutContinue_Collapse, 0);
    style.maxLinesAuto = 1;
    style.maxHeight = prLayoutLengthPx(30);
    PrLayoutNode box = f.element(root, style, nullptr, nullptr, &font);
    f.text(box, "1 2 ");
    f.text(f.element(box, inlineBox(), nullptr, nullptr, &large), "3");
    f.text(box, " ");
    f.text(f.element(box, inlineBox(), nullptr, nullptr, &large), "4");
    f.text(box, " 5 6 7 8 ");
    f.text(f.element(box, inlineBox(), nullptr, nullptr, &large), "9");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(glyphsOf(f.tree, font).count() == 10);
    CHECK(prRectHeight(f.bounds(box)) == 30);
}

TEST_CASE("balance clamps again where balancing the lines before the clamp point makes them overflow") {
    // `1 2 3 4 5 6` in 90px, with `3` and `4` twice as large, and room for 30px. Stable breaks `1 2 3 4`, 20px tall,
    // and `5 6`, which fit with no clamp point. Balanced, `4` moves to the second line, which becomes too tall, so the
    // clamp point comes after the first, which ends with the ellipsis (css-overflow-4/#continue).
    Fixture f;
    PrLayoutFontStyle font = ahem(f, PrLayoutTextWrapStyle_Balance);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutFontStyle large = font;
    const PrFontFamily families[] = {f.family("Ahem.ttf", "Ahem")};
    large.font = textFontOf(20, families);
    large.lineHeight = prLayoutLineHeightPx(20);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle style = clamped(90, PrLayoutContinue_Collapse, 0);
    style.maxLinesAuto = 1;
    style.maxHeight = prLayoutLengthPx(30);
    PrLayoutNode box = f.element(root, style, nullptr, nullptr, &font);
    f.text(box, "1 2 ");
    f.text(f.element(box, inlineBox(), nullptr, nullptr, &large), "3");
    f.text(box, " ");
    f.text(f.element(box, inlineBox(), nullptr, nullptr, &large), "4");
    f.text(box, " 5 6");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(glyphsOf(f.tree, font).count() == 5);
    CHECK(prRectHeight(f.bounds(box)) == 20);
}

TEST_CASE("with no block overflow ellipsis, the line before the clamp point keeps its content for balance") {
    // In 50px, auto breaks `aa bb`, `cc` and `dddddddddd`, which overflows. With no ellipsis, the line before the clamp
    // point shows all of its word, and balance, which needs lines that fit, keeps the breaks.
    Fixture f;
    PrLayoutFontStyle font = ahem(f, PrLayoutTextWrapStyle_Balance);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 3), nullptr, nullptr, &font);
    f.text(box, "aa bb cc dddddddddd");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(glyphsOf(f.tree, font).count() == 16);
    CHECK(prRectHeight(f.bounds(box)) == 30);
}

TEST_CASE("a balanced block that stable breaks taller finds the clamp point as stable breaks it") {
    // `1 2 3 4 5 6` in 90px, with `4` and `6` twice as large, in a block in a container with room for 30px. Stable
    // breaks `1 2 3 4`, 20px tall, and `5 6`, 20px tall, so the clamp point is after the first line, which ends with
    // the ellipsis `zz` after `1 2 3`. Balance alone breaks `1 2 3` and `4 5 6`, 30px in all, which fits. The first
    // layout keeps that block, and the layout that finds the clamp point does not reuse it (css-overflow-4/#continue).
    Fixture f;
    PrLayoutFontStyle font = ahem(f, PrLayoutTextWrapStyle_Balance);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutFontStyle large = font;
    const PrFontFamily families[] = {f.family("Ahem.ttf", "Ahem")};
    large.font = textFontOf(20, families);
    large.lineHeight = prLayoutLineHeightPx(20);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle style = clamped(90, PrLayoutContinue_Collapse, 0);
    style.maxLinesAuto = 1;
    style.maxHeight = prLayoutLengthPx(30);
    PrLayoutNode box = f.element(root, style, nullptr, nullptr, &font);
    PrLayoutNode paragraph = f.element(box, block(), nullptr, nullptr, &font);
    f.text(paragraph, "1 2 3 ");
    f.text(f.element(paragraph, inlineBox(), nullptr, nullptr, &large), "4");
    f.text(paragraph, " 5 ");
    f.text(f.element(paragraph, inlineBox(), nullptr, nullptr, &large), "6");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(glyphsOf(f.tree, font).count() == 5);
}

TEST_CASE("balance balances the lines before one whose content the ellipsis displaces entirely") {
    // In 80px, auto breaks `aa bb cc`, `dd`, an inline-block as wide as the line, and `ee`. The ellipsis `zz` displaces
    // the inline-block, and balance breaks the lines before it into `aa bb` and `cc dd`.
    Fixture f;
    PrLayoutFontStyle font = ahem(f, PrLayoutTextWrapStyle_Balance);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(80, PrLayoutContinue_Collapse, 3), nullptr, nullptr, &font);
    PrLayoutBoxStyle atomic = block(10);
    atomic.display = PrLayoutDisplay_InlineBlock;
    atomic.width = prLayoutLengthPx(80);
    f.text(box, "aa bb cc dd ");
    f.element(box, atomic);
    f.text(box, " ee");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(widthsOf(f.tree, font) == widths({50, 50, 20}));
    CHECK(prRectHeight(f.bounds(box)) == 30);
}

TEST_CASE("a line whose content the ellipsis displaces is as tall as the strut, inside a box from the line before") {
    // A span whose lines are 40px tall holds `aa` and an inline-block as wide as the line. The ellipsis displaces the
    // inline-block on the second line, which is then as tall as the container's strut.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutFontStyle tall = font;
    tall.lineHeight = prLayoutLineHeightPx(40);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 2), nullptr, nullptr, &font);
    PrLayoutNode span = f.element(box, inlineBox(), nullptr, nullptr, &tall);
    PrLayoutBoxStyle atomic = block(10);
    atomic.display = PrLayoutDisplay_InlineBlock;
    atomic.width = prLayoutLengthPx(50);
    f.text(span, "aa ");
    f.element(span, atomic);
    f.text(box, " bb");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(prRectHeight(f.bounds(box)) == 50);
}

TEST_CASE("the clamp point is found where the flow placed the content, before alignment moves it") {
    // `aa bb`, `cc dd` and `ee ff` in a container 100px tall whose content is aligned to its end, clamped after two
    // lines. The clamp point is after the second line as the flow placed it, 20px from the top, which ends with the
    // ellipsis.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle style = clamped(50, PrLayoutContinue_Collapse, 2);
    style.height = prLayoutLengthPx(100);
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    flex.alignContent = PrLayoutAlignment_End;
    PrLayoutNode box = f.element(root, style, nullptr, nullptr, &font, &flex);
    f.text(box, "aa bb cc dd ee ff");
    f.layout(px(400, 400));
    CHECK(verified(f.tree));
    Array<PaintedLine> lines = paintedLines(f.tree, font);
    REQUIRE(lines.count() == 2);
    CHECK(lines[0].width == 50);
    CHECK(lines[1].width == 40);
}

TEST_CASE("a float past the clamp point is not shown, and one before it stays whole") {
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 1), nullptr, nullptr, &font);
    PrLayoutBoxStyle floating = block(30);
    floating.width = prLayoutLengthPx(10);
    floating.floating = PrLayoutFloat_Right;
    PrLayoutNode before = f.element(box, floating);
    f.text(box, "aa bb cc dd");
    PrLayoutNode after = f.element(box, floating);
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(prRectHeight(f.bounds(before)) == 30);
    CHECK(prRectHeight(f.bounds(after)) == 0);
}

TEST_CASE("the lines of an independent formatting context do not count, and the clamp point is never inside it") {
    // One line, then a flow root of two lines, then two lines of the last block, whose second is past the clamp point.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 2), nullptr, nullptr, &font);
    f.text(f.element(box, block(), nullptr, nullptr, &font), "aa");
    PrLayoutBoxStyle independent = block();
    independent.display = PrLayoutDisplay_FlowRoot;
    PrLayoutNode flowRoot = f.element(box, independent, nullptr, nullptr, &font);
    f.text(flowRoot, "aa bb cc dd");
    PrLayoutNode last = f.element(box, block(), nullptr, nullptr, &font);
    f.text(last, "aa bb cc dd");
    PrLayoutNode after = f.element(box, block(10));
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(prRectHeight(f.bounds(flowRoot)) == 20);
    CHECK(prRectHeight(f.bounds(last)) == 10);
    CHECK(prRectHeight(f.bounds(box)) == 40);
    CHECK(prRectHeight(f.bounds(after)) == 0);
}

TEST_CASE("a box out of flow past the clamp point shows if the container holds it") {
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle style = clamped(50, PrLayoutContinue_Collapse, 1);
    style.position = PrLayoutPosition_Relative;
    PrLayoutNode box = f.element(root, style, nullptr, nullptr, &font);
    f.text(box, "aa bb cc dd ");
    PrLayoutBoxStyle absolute = block(10);
    absolute.position = PrLayoutPosition_Absolute;
    absolute.width = prLayoutLengthPx(10);
    PrLayoutNode placed = f.element(box, absolute);
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    PrRect bounds = f.bounds(placed);
    CHECK(prRectHeight(bounds) == 10);
    // Its static position is where the content shown ends.
    CHECK(bounds.top == 10);
}

TEST_CASE("a change deep inside a clamp container lays it out again, each time") {
    // The marks of a change are cleared by the layout that takes it in, so that the next change reaches the container.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 5), nullptr, nullptr, &font);
    PrLayoutNode outer = f.element(box, block(), nullptr, nullptr, &font);
    PrLayoutNode inner = f.element(outer, block(), nullptr, nullptr, &font);
    PrLayoutNode innermost = f.element(inner, block(), nullptr, nullptr, &font);
    PrLayoutNode text = f.text(innermost, "aa");
    f.layout(px(200, 200));
    CHECK(prRectHeight(f.bounds(box)) == 10);
    prLayoutNodeSetText(f.tree, text, "aa bb cc");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(prRectHeight(f.bounds(box)) == 20);
    prLayoutNodeSetText(f.tree, text, "aa bb cc dd ee ff gg");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(prRectHeight(f.bounds(box)) == 40);
    f.element(inner, block(7));
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(prRectHeight(f.bounds(box)) == 47);
}

TEST_CASE("the content of a clamp container is taken from the caches where the clamp does not change it") {
    // Five blocks of one line each, clamped after the fourth line, which ends with the ellipsis. The first three are
    // the same clamped or not, and are reused when the text of the last, past the clamp point, changes.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 4), nullptr, nullptr, &font);
    PrLayoutNode texts[5];
    for (PrLayoutNode& text : texts)
        text = f.text(f.element(box, block(), nullptr, nullptr, &font), "aa bb");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(widthsOf(f.tree, font) == widths({50, 50, 50, 40}));
    prLayoutNodeSetText(f.tree, texts[4], "cc dd");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(prLayoutTreeStats(f.tree).blocksReused >= 3);
    CHECK(widthsOf(f.tree, font) == widths({50, 50, 50, 40}));
    CHECK(prRectHeight(f.bounds(box)) == 40);
}

TEST_CASE("relative positioning moves boxes in a clamp container but not its clamp point") {
    // The second block is moved down 15px and its percentage inset is auto, its containing block's block size being
    // indefinite. Its lines are the third and fourth, so the clamp after the third ends its first with the ellipsis.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 3), nullptr, nullptr, &font);
    f.text(f.element(box, block(), nullptr, nullptr, &font), "aa bb cc dd");
    PrLayoutBoxStyle moved = block();
    moved.position = PrLayoutPosition_Relative;
    moved.inset[PrRectSide_Top] = prLayoutLengthPx(15);
    PrLayoutNode second = f.element(box, moved, nullptr, nullptr, &font);
    f.text(second, "ee ff gg hh");
    PrLayoutBoxStyle percent = block();
    percent.position = PrLayoutPosition_Relative;
    percent.inset[PrRectSide_Top] = prLayoutLengthPercent(50);
    PrLayoutNode inner = f.element(second, percent, nullptr, nullptr, &font);
    f.text(inner, "ii");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(widthsOf(f.tree, font) == widths({50, 50, 40}));
    CHECK(prRectHeight(f.bounds(box)) == 30);
    CHECK(f.bounds(second).top == 35);
}

TEST_CASE("a box out of flow past the clamp point shows if a box that the clamp cuts holds it") {
    // The relatively positioned block holds the box, and shows its first line: the box is placed at the end of what it
    // shows. A box that a block past the clamp point holds does not show.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 1), nullptr, nullptr, &font);
    PrLayoutBoxStyle relative = block();
    relative.position = PrLayoutPosition_Relative;
    PrLayoutNode holder = f.element(box, relative, nullptr, nullptr, &font);
    f.text(holder, "aa bb cc dd ");
    PrLayoutBoxStyle absolute = block(10);
    absolute.position = PrLayoutPosition_Absolute;
    absolute.width = prLayoutLengthPx(10);
    PrLayoutNode placed = f.element(holder, absolute);
    PrLayoutNode past = f.element(box, relative, nullptr, nullptr, &font);
    PrLayoutNode hidden = f.element(past, absolute);
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    PrRect bounds = f.bounds(placed);
    CHECK(prRectHeight(bounds) == 10);
    CHECK(bounds.top == 10);
    CHECK(prRectHeight(f.bounds(hidden)) == 0);
}

TEST_CASE("a float between blocks past the clamp point does not show, nor grow the container") {
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 2), nullptr, nullptr, &font);
    f.text(f.element(box, block(), nullptr, nullptr, &font), "aa bb cc");
    PrLayoutBoxStyle floating = block(30);
    floating.floating = PrLayoutFloat_Left;
    floating.width = prLayoutLengthPx(10);
    PrLayoutNode hidden = f.element(box, floating);
    f.text(f.element(box, block(), nullptr, nullptr, &font), "dd");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(prRectHeight(f.bounds(box)) == 20);
    CHECK(prRectHeight(f.bounds(hidden)) == 0);
}

TEST_CASE("the last line of a block just before the clamp point ends with the ellipsis") {
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutFontStyle pre = font;
    pre.whiteSpaceCollapse = PrLayoutWhiteSpaceCollapse_Preserve;
    pre.textWrapMode = PrLayoutTextWrapMode_Nowrap;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 4), nullptr, nullptr, &font);
    f.text(f.element(box, block(), nullptr, nullptr, &pre), "aa\nbb\ncc\ndd");
    PrLayoutBoxStyle floating = block(30);
    floating.floating = PrLayoutFloat_Left;
    floating.width = prLayoutLengthPx(10);
    f.element(box, floating);
    f.text(f.element(box, block(), nullptr, nullptr, &font), "ee");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(widthsOf(f.tree, font) == widths({20, 20, 20, 40}));
    CHECK(prRectHeight(f.bounds(box)) == 40);
}

TEST_CASE("a float past the clamp point in an anonymous block of its own does not show, nor keep the ellipsis") {
    // White space around the float puts it in an anonymous block box with no lines, which comes between no lines.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 2), nullptr, nullptr, &font);
    f.text(f.element(box, block(), nullptr, nullptr, &font), "aa bb cc");
    f.text(box, " ");
    PrLayoutBoxStyle floating = block(30);
    floating.floating = PrLayoutFloat_Left;
    floating.width = prLayoutLengthPx(10);
    PrLayoutNode hidden = f.element(box, floating);
    f.text(box, " ");
    f.text(f.element(box, block(), nullptr, nullptr, &font), "dd");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(widthsOf(f.tree, font) == widths({50, 40}));
    CHECK(prRectHeight(f.bounds(box)) == 20);
    CHECK(prRectHeight(f.bounds(hidden)) == 0);
}

TEST_CASE("discard ends its content at the first forced region break, which collapse ignores") {
    // Three blocks of a line each, the second with a break before it.
    struct Case {
        PrLayoutContinue mode;
        PrLayoutBreak before;
        uint32_t lines;
    };
    const Case cases[] = {
        {PrLayoutContinue_Discard, PrLayoutBreak_Region, 1},
        {PrLayoutContinue_Discard, PrLayoutBreak_Always, 1},
        {PrLayoutContinue_Discard, PrLayoutBreak_Column, 3},
        {PrLayoutContinue_Collapse, PrLayoutBreak_Region, 3},
    };
    for (const Case& c : cases) {
        Fixture f;
        PrLayoutFontStyle font = ahem(f);
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
        PrLayoutNode box = f.element(root, clamped(50, c.mode, 0), nullptr, nullptr, &font);
        f.text(f.element(box, block(), nullptr, nullptr, &font), "aa");
        PrLayoutFragmentationStyle breaks = prLayoutFragmentationStyleDefault();
        breaks.breakBefore = c.before;
        f.text(fragmented(f, box, block(), font, breaks), "bb");
        f.text(f.element(box, block(), nullptr, nullptr, &font), "cc");
        f.layout(px(200, 200));
        CHECK(verified(f.tree));
        CHECK(widthsOf(f.tree, font).count() == c.lines);
        CHECK(prRectHeight(f.bounds(box)) == 10 * double(c.lines));
    }
}

TEST_CASE("a multi-column container that discards shows no column past its count, and ends its last with the ellipsis") {
    // Three columns 30px wide, with gaps of 1em, 10px, and 20px tall, hold a word on each line, two lines a column. The
    // seventh word is past the region break, and the ellipsis `z` follows the sixth, from 100px.
    const PrLayoutContinue modes[] = {PrLayoutContinue_Normal, PrLayoutContinue_Discard};
    for (PrLayoutContinue mode : modes) {
        Fixture f;
        PrLayoutFontStyle font = ahem(f);
        font.blockEllipsis = prLayoutStringIntern(f.tree, "z");
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
        PrLayoutBoxStyle box = clamped(110, mode, 0);
        box.height = prLayoutLengthPx(20);
        PrLayoutFragmentationStyle columns = prLayoutFragmentationStyleDefault();
        columns.columnCount = 3;
        f.text(fragmented(f, root, box, font, columns), "aa bb cc dd ee ff gg");
        f.layout(px(200, 200));
        CHECK(verified(f.tree));
        Array<DrawnGlyph> glyphs = glyphsOf(f.tree, font);
        double right = 0;
        for (const DrawnGlyph& glyph : glyphs)
            right = glyph.x + double(glyph.size) > right ? glyph.x + double(glyph.size) : right;
        if (mode == PrLayoutContinue_Discard) {
            CHECK(glyphs.count() == 13);
            CHECK(right == 110);
        } else {
            CHECK(glyphs.count() == 14);
            CHECK(right == 140);
        }
    }
}

TEST_CASE("a balanced multi-column container that discards is as tall as the columns it shows") {
    // Four blocks of a word each, with a column break after each, in three columns of no set height.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutFragmentationStyle columns = prLayoutFragmentationStyleDefault();
    columns.columnCount = 3;
    PrLayoutNode box = fragmented(f, root, clamped(110, PrLayoutContinue_Discard, 0), font, columns);
    PrLayoutFragmentationStyle breaks = prLayoutFragmentationStyleDefault();
    breaks.breakAfter = PrLayoutBreak_Column;
    const PrStringView words[] = {"aa", "bb", "cc", "dd"};
    for (PrStringView word : words)
        f.text(fragmented(f, box, block(), font, breaks), word);
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(glyphsOf(f.tree, font).count() == 6);
    CHECK(prRectHeight(f.bounds(box)) == 10);
}

TEST_CASE("a box that the clamp cuts is cut whether it slices its decorations or clones them") {
    const PrLayoutBoxDecorationBreak decorations[] = {
        PrLayoutBoxDecorationBreak_Slice,
        PrLayoutBoxDecorationBreak_Clone,
    };
    for (PrLayoutBoxDecorationBreak decoration : decorations) {
        Fixture f;
        PrLayoutFontStyle font = ahem(f);
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
        PrLayoutNode box = f.element(root, clamped(20, PrLayoutContinue_Collapse, 1), nullptr, nullptr, &font);
        PrLayoutFragmentationStyle fragmentation = prLayoutFragmentationStyleDefault();
        fragmentation.boxDecorationBreak = decoration;
        PrLayoutNode cut = fragmented(f, box, block(), font, fragmentation);
        f.text(cut, "aa bb");
        PrLayoutNode past = f.element(cut, block(), nullptr, nullptr, &font);
        f.text(past, "cc");
        f.layout(px(200, 200));
        CHECK(verified(f.tree));
        CHECK(prRectHeight(f.bounds(cut)) == 10);
        CHECK(prRectHeight(f.bounds(box)) == 10);
    }
}

TEST_CASE("a float of a line-clamp container is clipped at its block-end content edge, and only there") {
    // The float is the container's child, a child of a block in its flow, and one that paints whole.
    for (int variant = 0; variant < 3; ++variant) {
        CAPTURE(variant);
        Fixture f;
        PrLayoutFontStyle font = ahem(f);
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
        PrLayoutNode floated = clippedFloat(f, root, font, variant == 1, variant == 2, false);
        f.layout(px(100, 100));
        CHECK(verified(f.tree));
        // The float stays whole in layout, and the container grows to hold only its line.
        CHECK(prRectHeight(f.bounds(floated)) == 40);
        Array<uint8_t> pixels = render(f.tree, 100, 100);
        // Inside the content box, and past its inline-start edge, the float shows.
        CHECK(pixel(pixels, 100, 25, 5) == "0 255 0 255");
        CHECK(pixel(pixels, 100, 15, 5) == "0 255 0 255");
        // Past the block-end content edge, in the padding and below the container, it does not.
        CHECK(pixel(pixels, 100, 25, 15) == "0 0 0 0");
        CHECK(pixel(pixels, 100, 25, 35) == "0 0 0 0");
        CHECK(f.hit(PrVec2{15, 5}) == floated);
        CHECK(f.hit(PrVec2{15, 15}) != floated);
    }
}

TEST_CASE("a clipped float adds nothing past the block-end content edge to the scrollable overflow") {
    for (int variant = 0; variant < 2; ++variant) {
        CAPTURE(variant);
        Fixture f;
        PrLayoutFontStyle font = ahem(f);
        PrLayoutBoxStyle scroller = block(10);
        scroller.overflowX = PrLayoutOverflow_Hidden;
        scroller.overflowY = PrLayoutOverflow_Hidden;
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
        PrLayoutNode scrolls = f.element(root, scroller);
        clippedFloat(f, scrolls, font, variant == 1, false, false);
        f.layout(px(100, 100));
        CHECK(verified(f.tree));
        PrLayoutScrollInfo info{};
        REQUIRE(prLayoutNodeScrollInfo(f.tree, scrolls, &info));
        // The container's line and its padding below, 20px in all.
        CHECK(prLayoutUnitToPx(info.content.bottom) == 20);
    }
}

TEST_CASE("a float of a line-clamp container that clips its content is clipped by both") {
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode floated = clippedFloat(f, root, font, false, false, true);
    f.layout(px(100, 100));
    CHECK(verified(f.tree));
    Array<uint8_t> pixels = render(f.tree, 100, 100);
    CHECK(pixel(pixels, 100, 25, 5) == "0 255 0 255");
    CHECK(pixel(pixels, 100, 15, 5) == "0 0 0 0");
    CHECK(pixel(pixels, 100, 25, 15) == "0 0 0 0");
    CHECK(f.hit(PrVec2{15, 5}) != floated);
}

TEST_CASE("the clip of a line-clamp container's floats follows its clamp, and a restyle that makes it one") {
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode floated = clippedFloat(f, root, font, true, false, false);
    PrLayoutNode box = prLayoutNodeParent(f.tree, prLayoutNodeParent(f.tree, floated));
    auto restyle = [&](PrLayoutContinue mode, uint16_t lines) {
        PrLayoutBoxStyle container = clamped(50, mode, lines);
        container.margin[PrRectSide_Left] = prLayoutLengthPx(20);
        container.padding[PrRectSide_Bottom] = prLayoutLengthPx(10);
        prLayoutNodeSetStyle(f.tree, box, f.style(container, nullptr, nullptr, &font));
        f.layout(px(100, 100));
        CHECK(verified(f.tree));
    };
    f.layout(px(100, 100));
    Array<uint8_t> pixels = render(f.tree, 100, 100);
    CHECK(pixel(pixels, 100, 25, 15) == "0 0 0 0");
    // Two lines show: the edge moves down by a line, while the block that holds the float keeps its fragment.
    restyle(PrLayoutContinue_Collapse, 2);
    pixels = render(f.tree, 100, 100);
    CHECK(pixel(pixels, 100, 25, 15) == "0 255 0 255");
    CHECK(pixel(pixels, 100, 25, 25) == "0 0 0 0");
    // No longer a line-clamp container, the box holds the whole float.
    restyle(PrLayoutContinue_Normal, 0);
    pixels = render(f.tree, 100, 100);
    CHECK(pixel(pixels, 100, 25, 35) == "0 255 0 255");
    // A line-clamp container again, it clips the float at its one line.
    restyle(PrLayoutContinue_Collapse, 1);
    pixels = render(f.tree, 100, 100);
    CHECK(pixel(pixels, 100, 25, 5) == "0 255 0 255");
    CHECK(pixel(pixels, 100, 25, 15) == "0 0 0 0");
}

TEST_CASE("a line-clamp container's floats are clipped where its layer places it") {
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    f.element(root, block(30));
    PrLayoutEffectStyle layer = prLayoutEffectStyleDefault();
    layer.layer = true;
    PrLayoutNode around = f.element(root, block(), nullptr, &layer);
    clippedFloat(f, around, font, false, false, false);
    f.layout(px(100, 100));
    CHECK(verified(f.tree));
    Array<uint8_t> pixels = render(f.tree, 100, 100);
    CHECK(pixel(pixels, 100, 25, 35) == "0 255 0 255");
    CHECK(pixel(pixels, 100, 25, 45) == "0 0 0 0");
}

TEST_CASE("a line-clamp container's floats are clipped at its block-end side in a vertical writing mode") {
    // In vertical-lr, lines stack from left to right, and a left float is at the top of the lines.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.writingMode = PrLayoutWritingMode_VerticalLr;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle container = block();
    container.height = prLayoutLengthPx(50);
    container.continueMode = PrLayoutContinue_Collapse;
    container.maxLines = 1;
    container.padding[PrRectSide_Right] = prLayoutLengthPx(10);
    PrLayoutNode box = f.element(root, container, nullptr, nullptr, &font);
    PrLayoutBoxStyle floating = block();
    floating.width = prLayoutLengthPx(40);
    floating.height = prLayoutLengthPx(20);
    floating.floating = PrLayoutFloat_Left;
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutNode floated = f.element(box, floating, &green, nullptr, &font);
    f.text(box, "aa bb cc");
    f.layout(px(100, 100));
    CHECK(verified(f.tree));
    CHECK(prRectWidth(f.bounds(box)) == 20);
    CHECK(prRectWidth(f.bounds(floated)) == 40);
    Array<uint8_t> pixels = render(f.tree, 100, 100);
    CHECK(pixel(pixels, 100, 5, 5) == "0 255 0 255");
    CHECK(pixel(pixels, 100, 15, 5) == "0 0 0 0");
    CHECK(pixel(pixels, 100, 35, 5) == "0 0 0 0");
}

TEST_CASE("a float in a block before the clamp point is clipped at the edge where the clamp moves it") {
    // The block that holds the float keeps its fragment as the clamp point moves past it, and the painting of its
    // floats is not replayed with the clip it had.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 2), nullptr, nullptr, &font);
    PrLayoutNode holder = f.element(box, block(), nullptr, nullptr, &font);
    PrLayoutBoxStyle floating = block(40);
    floating.width = prLayoutLengthPx(20);
    floating.floating = PrLayoutFloat_Left;
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    f.element(holder, floating, &green);
    f.text(holder, "aa");
    f.text(f.element(box, block(), nullptr, nullptr, &font), "bb cc dd");
    f.layout(px(100, 100));
    CHECK(verified(f.tree));
    Array<uint8_t> pixels = render(f.tree, 100, 100);
    CHECK(pixel(pixels, 100, 5, 15) == "0 255 0 255");
    CHECK(pixel(pixels, 100, 5, 25) == "0 0 0 0");
    prLayoutNodeSetStyle(f.tree, box, f.style(clamped(50, PrLayoutContinue_Collapse, 3), nullptr, nullptr, &font));
    f.layout(px(100, 100));
    CHECK(verified(f.tree));
    pixels = render(f.tree, 100, 100);
    CHECK(pixel(pixels, 100, 5, 25) == "0 255 0 255");
    CHECK(pixel(pixels, 100, 5, 35) == "0 0 0 0");
}

TEST_CASE("a line-clamp container that a column break splits clips its floats only in its last piece") {
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    // Two columns of 95px, 30px tall, with a gap of 10px: the second starts at 105.
    PrLayoutBoxStyle multicol = block(30);
    multicol.width = prLayoutLengthPx(200);
    PrLayoutFragmentationStyle columns = prLayoutFragmentationStyleDefault();
    columns.columnCount = 2;
    columns.columnFill = PrLayoutColumnFill_Auto;
    PrLayoutNode container = fragmented(f, root, multicol, font, columns);
    // Four lines of one word each, beside floats 10px wide on the right: three in a first block, which fills the first
    // column, and one in a second, which starts the second column and holds the second float. The container's content
    // ends 10px down the second column.
    PrLayoutNode clamp = f.element(container, clamped(95, PrLayoutContinue_Collapse, 4), nullptr, nullptr, &font);
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutNode opening = f.element(clamp, block(), nullptr, nullptr, &font);
    PrLayoutBoxStyle early = block(20);
    early.width = prLayoutLengthPx(10);
    early.floating = PrLayoutFloat_Right;
    PrLayoutNode first = f.element(opening, early, &green);
    f.text(opening, "aaaaaaaa bbbbbbbb cccccccc");
    PrLayoutNode closing = f.element(clamp, block(), nullptr, nullptr, &font);
    PrLayoutBoxStyle late = block(20);
    late.width = prLayoutLengthPx(10);
    late.floating = PrLayoutFloat_Right;
    PrLayoutNode last = f.element(closing, late, &green);
    f.text(closing, "dddddddd eeeeeeee ffffffff");
    f.layout(px(200, 100));
    CHECK(verified(f.tree));
    PrRect lastAt = f.bounds(last);
    CHECK(double(lastAt.left) == 190);
    CHECK(double(lastAt.top) == 0);
    Array<uint8_t> pixels = render(f.tree, 200, 100);
    // The float in the first piece shows whole: that piece's content goes on in the next column.
    CHECK(pixel(pixels, 200, 90, 15) == "0 255 0 255");
    CHECK(f.hit(PrVec2{90, 15}) == first);
    // The float in the last piece shows down to the container's block-end content edge, and no further.
    CHECK(pixel(pixels, 200, 195, 5) == "0 255 0 255");
    CHECK(pixel(pixels, 200, 195, 15) == "0 0 0 0");
    CHECK(f.hit(PrVec2{195, 5}) == last);
    CHECK(f.hit(PrVec2{195, 15}) != last);
}

TEST_CASE("a line-clamp container that a column break splits counts its lines on from its earlier pieces") {
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    // Two columns 30px tall: the first holds three lines, and the second the fourth, after which the clamp cuts.
    PrLayoutBoxStyle multicol = block(30);
    multicol.width = prLayoutLengthPx(200);
    PrLayoutFragmentationStyle columns = prLayoutFragmentationStyleDefault();
    columns.columnCount = 2;
    columns.columnFill = PrLayoutColumnFill_Auto;
    PrLayoutNode container = fragmented(f, root, multicol, font, columns);
    PrLayoutNode clamp = f.element(container, clamped(95, PrLayoutContinue_Collapse, 4), nullptr, nullptr, &font);
    f.text(clamp, "aaaaaaaa bbbbbbbb cccccccc dddddddd eeeeeeee ffffffff");
    f.layout(px(200, 100));
    CHECK(verified(f.tree));
    CHECK(glyphsOf(f.tree, font).count() == 32);
    PrLayoutRect boxes[3];
    REQUIRE(prLayoutNodeBoxes(f.tree, clamp, PrLayoutCoordinates_Viewport, boxes, 3) == 2);
    CHECK(prRectHeight(prLayoutRectToPx(boxes[1])) == 10);
}

TEST_CASE("a line-clamp container whose clamp point a column break meets ends in the column before it") {
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    // Two columns 30px tall: the first holds three lines, after which the clamp cuts, and the third ends with the
    // ellipsis.
    PrLayoutBoxStyle multicol = block(30);
    multicol.width = prLayoutLengthPx(200);
    PrLayoutFragmentationStyle columns = prLayoutFragmentationStyleDefault();
    columns.columnCount = 2;
    columns.columnFill = PrLayoutColumnFill_Auto;
    PrLayoutNode container = fragmented(f, root, multicol, font, columns);
    PrLayoutNode clamp = f.element(container, clamped(95, PrLayoutContinue_Collapse, 3), nullptr, nullptr, &font);
    f.text(clamp, "aaaaaa bbbbbb cccccc dddddd eeeeee ffffff");
    f.layout(px(200, 100));
    CHECK(verified(f.tree));
    CHECK(glyphsOf(f.tree, font).count() == 20);
    CHECK(widthsOf(f.tree, font) == widths({60, 60, 80}));
    PrLayoutRect boxes[3];
    CHECK(prLayoutNodeBoxes(f.tree, clamp, PrLayoutCoordinates_Viewport, boxes, 3) == 1);
}

TEST_CASE("a float that a column break splits is clipped in the line-clamp container's last piece") {
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle multicol = block(30);
    multicol.width = prLayoutLengthPx(200);
    PrLayoutFragmentationStyle columns = prLayoutFragmentationStyleDefault();
    columns.columnCount = 2;
    columns.columnFill = PrLayoutColumnFill_Auto;
    PrLayoutNode container = fragmented(f, root, multicol, font, columns);
    // A float 50px tall beside the first three lines fills the first column and goes on 20px down the second, where the
    // container's content ends 10px down, after its fourth line.
    PrLayoutNode clamp = f.element(container, clamped(95, PrLayoutContinue_Collapse, 4), nullptr, nullptr, &font);
    PrLayoutBoxStyle tall = block(50);
    tall.width = prLayoutLengthPx(10);
    tall.floating = PrLayoutFloat_Right;
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutNode floated = f.element(clamp, tall, &green);
    f.text(clamp, "aaaaaaaa bbbbbbbb cccccccc dddddddd eeeeeeee ffffffff");
    f.layout(px(200, 100));
    CHECK(verified(f.tree));
    Array<uint8_t> pixels = render(f.tree, 200, 100);
    CHECK(pixel(pixels, 200, 90, 25) == "0 255 0 255");
    CHECK(pixel(pixels, 200, 195, 5) == "0 255 0 255");
    CHECK(pixel(pixels, 200, 195, 15) == "0 0 0 0");
    CHECK(f.hit(PrVec2{195, 5}) == floated);
    CHECK(f.hit(PrVec2{195, 15}) != floated);
}

TEST_CASE("a line-clamp container with max-lines auto that a column break splits fits what its earlier pieces left") {
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle multicol = block(30);
    multicol.width = prLayoutLengthPx(200);
    PrLayoutFragmentationStyle columns = prLayoutFragmentationStyleDefault();
    columns.columnCount = 2;
    columns.columnFill = PrLayoutColumnFill_Auto;
    PrLayoutNode container = fragmented(f, root, multicol, font, columns);
    // A container 50px tall: three lines in the first column, and the two that the 20px left of it hold in the second.
    PrLayoutBoxStyle box = clamped(95, PrLayoutContinue_Collapse, 0);
    box.maxLinesAuto = 1;
    box.height = prLayoutLengthPx(50);
    PrLayoutNode clamp = f.element(container, box, nullptr, nullptr, &font);
    f.text(clamp, "aaaaaaaa bbbbbbbb cccccccc dddddddd eeeeeeee ffffffff gggggggg");
    f.layout(px(200, 100));
    CHECK(verified(f.tree));
    CHECK(glyphsOf(f.tree, font).count() == 40);
    PrLayoutRect boxes[3];
    REQUIRE(prLayoutNodeBoxes(f.tree, clamp, PrLayoutCoordinates_Viewport, boxes, 3) == 2);
    CHECK(prRectHeight(prLayoutRectToPx(boxes[1])) == 20);
}

TEST_CASE("a padded line-clamp container with max-lines auto that a column break splits clamps where its height ends") {
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle multicol = block(30);
    multicol.width = prLayoutLengthPx(200);
    PrLayoutFragmentationStyle columns = prLayoutFragmentationStyleDefault();
    columns.columnCount = 2;
    columns.columnFill = PrLayoutColumnFill_Auto;
    PrLayoutNode container = fragmented(f, root, multicol, font, columns);
    // A content box 40px tall below 10px of padding: two lines in the first column, after the padding, and the two that
    // the 20px left of it hold in the second.
    PrLayoutBoxStyle box = clamped(95, PrLayoutContinue_Collapse, 0);
    box.maxLinesAuto = 1;
    box.height = prLayoutLengthPx(40);
    box.padding[PrRectSide_Top] = prLayoutLengthPx(10);
    PrLayoutNode clamp = f.element(container, box, nullptr, nullptr, &font);
    f.text(clamp, "aaaaaaaa bbbbbbbb cccccccc dddddddd eeeeeeee ffffffff");
    f.layout(px(200, 100));
    CHECK(verified(f.tree));
    CHECK(glyphsOf(f.tree, font).count() == 32);
    PrLayoutRect boxes[3];
    REQUIRE(prLayoutNodeBoxes(f.tree, clamp, PrLayoutCoordinates_Viewport, boxes, 3) == 2);
    CHECK(prRectHeight(prLayoutRectToPx(boxes[0])) == 30);
    CHECK(prRectHeight(prLayoutRectToPx(boxes[1])) == 20);
}

TEST_CASE("a clamp cuts the lines of a box of fixed height that holds its clamp point") {
    // Two lines are allowed in a block that holds three: 100px tall, or 15px, which its second line overflows. The
    // third is past the clamp point. Where the content past it collapses, the block keeps its height, which the
    // container ends with. Where it is discarded, a break at the clamp point slices the 100px block there, and the 15px
    // one ends before it.
    struct Case {
        PrLayoutContinue mode;
        float height;
        float cut;
    };
    const Case cases[] = {
        {PrLayoutContinue_Collapse, 100, 100},
        {PrLayoutContinue_Collapse, 15, 15},
        {PrLayoutContinue_Discard, 100, 20},
        {PrLayoutContinue_Discard, 15, 15},
    };
    for (const Case& c : cases) {
        CAPTURE(c.mode);
        CAPTURE(c.height);
        Fixture f;
        PrLayoutFontStyle font = ahem(f);
        font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
        font.whiteSpaceCollapse = PrLayoutWhiteSpaceCollapse_Preserve;
        font.textWrapMode = PrLayoutTextWrapMode_Nowrap;
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
        PrLayoutNode box = f.element(root, clamped(50, c.mode, 2), nullptr, nullptr, &font);
        PrLayoutNode tall = f.element(box, block(c.height), nullptr, nullptr, &font);
        f.text(tall, "aa\nbb\ncc");
        f.layout(px(200, 200));
        CHECK(verified(f.tree));
        CHECK(widthsOf(f.tree, font) == widths({20, 40}));
        CHECK(prRectHeight(f.bounds(tall)) == c.cut);
    }
}

TEST_CASE("a box that a clamp cuts keeps its block-end padding if its content collapses, and slices it if discarded") {
    const PrLayoutContinue modes[] = {PrLayoutContinue_Collapse, PrLayoutContinue_Discard};
    for (PrLayoutContinue mode : modes) {
        CAPTURE(mode);
        Fixture f;
        PrLayoutFontStyle font = ahem(f);
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
        PrLayoutNode box = f.element(root, clamped(20, mode, 2), nullptr, nullptr, &font);
        PrLayoutBoxStyle padded = block();
        padded.padding[PrRectSide_Bottom] = prLayoutLengthPx(5);
        PrLayoutNode cut = f.element(box, padded, nullptr, nullptr, &font);
        f.text(cut, "aa bb cc");
        f.text(f.element(box, block(), nullptr, nullptr, &font), "dd");
        f.layout(px(200, 200));
        CHECK(verified(f.tree));
        float expected = mode == PrLayoutContinue_Collapse ? 25.0f : 20.0f;
        CHECK(prRectHeight(f.bounds(cut)) == expected);
        CHECK(prRectHeight(f.bounds(box)) == expected);
    }
}

TEST_CASE("content of a box that overflows it before the clamp point shows, though it reaches past the point") {
    // A block 10px tall whose three lines overflow it to 30px, then a block of two lines from 10px. Four lines are
    // allowed, so the clamp point is after the fourth, at 20px, and the first block's third line, the widest of the
    // lines that share its row, shows past it.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.whiteSpaceCollapse = PrLayoutWhiteSpaceCollapse_Preserve;
    font.textWrapMode = PrLayoutTextWrapMode_Nowrap;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 4), nullptr, nullptr, &font);
    f.text(f.element(box, block(10), nullptr, nullptr, &font), "a\nb\ncccccc");
    f.text(f.element(box, block(), nullptr, nullptr, &font), "d\ne");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(widthsOf(f.tree, font) == widths({10, 10, 60}));
    CHECK(prRectHeight(f.bounds(box)) == 20);
}

TEST_CASE("auto counts the block-end margins that a clamp keeps in the boxes around a clamp opportunity") {
    // A container that allows 100px holds a block with a 1px bottom border around a block with a 60px bottom margin and
    // ten lines. Three lines, the margin and the border take 91px, and four would take 101px.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    font.whiteSpaceCollapse = PrLayoutWhiteSpaceCollapse_Preserve;
    font.textWrapMode = PrLayoutTextWrapMode_Nowrap;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle style = clamped(50, PrLayoutContinue_Collapse, 0);
    style.maxLinesAuto = 1;
    style.maxHeight = prLayoutLengthPx(100);
    PrLayoutNode box = f.element(root, style, nullptr, nullptr, &font);
    PrLayoutBoxStyle bordered = block();
    bordered.border[PrRectSide_Bottom] = prLayoutUnitFromPx(1);
    PrLayoutNode outer = f.element(box, bordered, nullptr, nullptr, &font);
    PrLayoutBoxStyle spaced = block();
    spaced.margin[PrRectSide_Bottom] = prLayoutLengthPx(60);
    f.text(f.element(outer, spaced, nullptr, nullptr, &font), "aa\nbb\ncc\ndd\nee\nff\ngg\nhh\nii\njj");
    f.text(f.element(box, block(), nullptr, nullptr, &font), "kk");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(widthsOf(f.tree, font) == widths({20, 20, 40}));
    CHECK(prRectHeight(f.bounds(outer)) == 91);
    CHECK(prRectHeight(f.bounds(box)) == 91);
}

TEST_CASE("the line that a clamp ends with the ellipsis shows it in what overflows a box before the clamp point") {
    // Two lines are allowed. The second is in a block that starts at 30px, in a child whose negative margin puts it at
    // 16px, above the block, and the clamp point is after the block. The block is laid out first with no clamp, and its
    // layout, which shows the line with no ellipsis, is not reused.
    Fixture f;
    PrLayoutFontStyle font = ahem(f);
    font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
    font.whiteSpaceCollapse = PrLayoutWhiteSpaceCollapse_Preserve;
    font.textWrapMode = PrLayoutTextWrapMode_Nowrap;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode box = f.element(root, clamped(50, PrLayoutContinue_Collapse, 2), nullptr, nullptr, &font);
    f.text(f.element(box, block(30), nullptr, nullptr, &font), "aa");
    PrLayoutBoxStyle bordered = block();
    bordered.border[PrRectSide_Top] = prLayoutUnitFromPx(1);
    PrLayoutNode holder = f.element(box, bordered, nullptr, nullptr, &font);
    PrLayoutBoxStyle raised = block();
    raised.margin[PrRectSide_Top] = prLayoutLengthPx(-15);
    f.text(f.element(holder, raised, nullptr, nullptr, &font), "bb");
    f.text(f.element(box, block(), nullptr, nullptr, &font), "cc");
    f.layout(px(200, 200));
    CHECK(verified(f.tree));
    CHECK(widthsOf(f.tree, font) == widths({20, 40}));
}

TEST_CASE("only the line before the clamp point ends with the ellipsis, not a line of another box beside it") {
    // A container that allows 40px holds a box whose lines overflow it, as one of no height or with size containment
    // does, then four lines of its own: the fourth comes before the clamp point, as the box's fourth line sits beside
    // it. Only the container's line ends with the ellipsis, zz, after the 3 that it holds.
    for (int contained = 0; contained < 2; ++contained) {
        CAPTURE(contained);
        Fixture f;
        PrLayoutFontStyle font = ahem(f);
        font.blockEllipsis = prLayoutStringIntern(f.tree, "zz");
        font.whiteSpaceCollapse = PrLayoutWhiteSpaceCollapse_Preserve;
        font.textWrapMode = PrLayoutTextWrapMode_Nowrap;
        PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
        PrLayoutBoxStyle style = clamped(100, PrLayoutContinue_Collapse, 0);
        style.maxLinesAuto = 1;
        style.maxHeight = prLayoutLengthPx(40);
        PrLayoutNode box = f.element(root, style, nullptr, nullptr, &font);
        PrLayoutBoxStyle inner = block(0);
        if (contained) {
            inner = block();
            inner.containInline = 1;
            inner.containBlock = 1;
        }
        PrLayoutBoxStyle beside = inner;
        beside.margin[PrRectSide_Left] = prLayoutLengthPx(50);
        f.text(f.element(box, beside, nullptr, nullptr, &font), "a\nb\nc\nd\ne");
        PrLayoutNode own = f.text(box, "0\n1\n2\n3\n4");
        f.layout(px(200, 200));
        CHECK(verified(f.tree));
        // The box beside the line is taken from the caches when the container's text changes past the clamp point: its
        // lines overflow it to the offset of the line, but none of them is the line.
        prLayoutNodeSetText(f.tree, own, "0\n1\n2\n3\n5");
        f.layout(px(200, 200));
        CHECK(verified(f.tree));
        CHECK(prLayoutTreeStats(f.tree).blocksReused == 2);
        uint16_t z = prFontCodePointGlyph(prTextFontMatchedFont(font.font, 0), 'z');
        Array<DrawnGlyph> ellipses;
        for (const DrawnGlyph& glyph : glyphsOf(f.tree, font))
            if (glyph.id == z)
                ellipses.push(glyph);
        REQUIRE(ellipses.count() == 2);
        CHECK(ellipses[0].x == 10);
        CHECK(ellipses[1].x == 20);
    }
}
