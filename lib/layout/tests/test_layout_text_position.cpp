// Positions in text: the caret before an offset of a text node's text, the boxes that a range of the text covers, and
// the position nearest a point.

#include "pr/draw_commands.h"
#include "pr/layout_frame.h"
#include "pr/layout_query.h"
#include "pr/mem.h"

#include "layout/tests/layout_fixture.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// A block of 20px Arimo on 40px lines, `width` px wide, holding one text node, with its white space as given.
struct Block {
    Fixture f;
    PrLayoutNode root = kPrLayoutNodeNone;
    PrLayoutNode text = kPrLayoutNodeNone;

    Block(const char* value, float width = 400,
            PrLayoutWhiteSpaceCollapse collapse = PrLayoutWhiteSpaceCollapse_Preserve,
            PrTextDirection direction = PrTextDirection_Ltr,
            PrLayoutWritingMode mode = PrLayoutWritingMode_HorizontalTb) {
        PrLayoutFontStyle font = prLayoutFontStyleDefault();
        font.font = textFontOf(20);
        font.lineHeight = prLayoutLineHeightPx(40);
        font.whiteSpaceCollapse = collapse;
        font.direction = direction;
        font.writingMode = mode;
        PrLayoutBoxStyle box = block();
        box.width = prLayoutLengthPx(width);
        root = f.element(kPrLayoutNodeNone, box, nullptr, nullptr, &font);
        text = f.text(root, value);
        f.layout(px(800, 600));
        CHECK(verified(f.tree));
    }

    // Returns the caret before `offset`, in px.
    PrRect caret(uint32_t offset, PrTextAffinity affinity = PrTextAffinity_Downstream) {
        PrLayoutRect rect{};
        REQUIRE(prLayoutNodeTextCaret(f.tree, text, offset, affinity, PrLayoutCoordinates_Viewport, &rect));
        return prLayoutRectToPx(rect);
    }

    // Returns the boxes of the bytes from `start` to `end`, in px.
    Array<PrRect> range(uint32_t start, uint32_t end) {
        PrLayoutRect out[16];
        uint32_t count = prLayoutNodeTextRangeBoxes(f.tree, text, start, end, PrLayoutCoordinates_Viewport, out, 16);
        Array<PrRect> rects;
        for (uint32_t i = 0; i < count && i < 16; ++i)
            rects.push(prLayoutRectToPx(out[i]));
        return rects;
    }

    // Returns the offset nearest `point`, in px.
    uint32_t at(PrVec2 point) {
        PrLayoutTextPosition position{};
        REQUIRE(prLayoutTextPositionFromPoint(f.tree, root, prLayoutVecFromPx(point), PrLayoutCoordinates_Viewport, nullptr,
            &position));
        CHECK(position.node == text);
        return position.offset;
    }
};

// What a list paints, through the lists it embeds, ignoring transforms: its rectangles, the colors of its glyph runs,
// and the clips pushed around them.
struct Painted {
    struct Fill {
        PrRect rect;
        PrColor16 color;
    };
    Array<Fill> rects;
    Array<PrColor16> glyphColors;
    uint32_t clips = 0;

    void read(const PrDrawList* list) {
        const PrDrawCommand* commands = prDrawListCommands(list);
        for (uint32_t i = 0; i < prDrawListCommandCount(list); ++i) {
            const PrDrawCommand& command = commands[i];
            switch (command.kind) {
                case PrDrawCommandKind_Embed: read(command.embed.list); break;
                case PrDrawCommandKind_Rect: rects.push(Fill{command.rect, command.color}); break;
                case PrDrawCommandKind_Glyphs: glyphColors.push(command.color); break;
                case PrDrawCommandKind_PushClipRect: ++clips; break;
                default: break;
            }
        }
    }
};

Painted paintOf(PrLayoutTree* tree) {
    PrDrawList* list = prDrawListCreate();
    prLayoutTreePaint(tree, list);
    Painted painted;
    painted.read(list);
    prDrawListRelease(list);
    return painted;
}

bool sameColor(PrColor16 a, PrColor16 b) {
    return prMemEquals(&a, &b, sizeof(PrColor16));
}

const PrColor16 kYellow = prColor16FromColor(PrColor{1, 1, 0, 1});
const PrColor16 kRed = prColor16FromColor(PrColor{1, 0, 0, 1});
const PrColor16 kBlue = prColor16FromColor(PrColor{0, 0, 1, 1});

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a caret has no width, spans the text across its line, and moves right through ltr text") {
    Block b("abc");
    PrRect box = b.f.bounds(b.text);
    PrRect first = b.caret(0);
    CHECK(first.left == doctest::Approx(box.left));
    CHECK(first.right == first.left);
    CHECK(first.top == doctest::Approx(box.top));
    CHECK(first.bottom == doctest::Approx(box.bottom));
    CHECK(b.caret(1).left > first.left);
    CHECK(b.caret(2).left > b.caret(1).left);
    CHECK(b.caret(3).left == doctest::Approx(box.right).epsilon(0.01));
    // An offset past the text is the end of it.
    CHECK(b.caret(9).left == b.caret(3).left);
}

TEST_CASE("a caret on a line that holds only a preserved break stands at that line's start") {
    Block b("ab\n\ncd");
    PrRect first = b.caret(0);
    PrRect empty = b.caret(3);
    PrRect last = b.caret(4);
    CHECK(empty.left == doctest::Approx(first.left));
    CHECK(empty.top == doctest::Approx(first.top + 40));
    CHECK(last.top == doctest::Approx(first.top + 80));
    // The break that ends the first line puts a caret before it at the end of that line.
    CHECK(b.caret(2).top == doctest::Approx(first.top));
    CHECK(b.caret(2).left > first.left);
    // A break adds no box of its own.
    CHECK(b.range(0, 6).count() == 2);
}

TEST_CASE("at a soft wrap, a caret stands at the next line's start downstream, and the line's end upstream") {
    Block b("aaaa bbbb", 60, PrLayoutWhiteSpaceCollapse_Collapse);
    PrRect down = b.caret(5, PrTextAffinity_Downstream);
    PrRect up = b.caret(5, PrTextAffinity_Upstream);
    CHECK(down.top == doctest::Approx(b.caret(0).top + 40));
    CHECK(down.left == doctest::Approx(b.caret(0).left));
    CHECK(up.top == doctest::Approx(b.caret(0).top));
    CHECK(up.left > b.caret(4).left);
}

TEST_CASE("collapsed white space stands within the space it collapsed to") {
    Block b("a    b", 400, PrLayoutWhiteSpaceCollapse_Collapse);
    CHECK(b.caret(1).left < b.caret(3).left);
    CHECK(b.caret(3).left < b.caret(5).left);
    CHECK(b.caret(5).left < b.caret(6).left);
}

TEST_CASE("a range covers one box for each line it reaches, between the carets at its ends") {
    Block b("aaaa bbbb", 60, PrLayoutWhiteSpaceCollapse_Collapse);
    Array<PrRect> rects = b.range(2, 7);
    REQUIRE(rects.count() == 2);
    CHECK(rects[0].left == doctest::Approx(b.caret(2).left));
    CHECK(rects[1].left == doctest::Approx(b.caret(5).left));
    CHECK(rects[1].right == doctest::Approx(b.caret(7).left));
    CHECK(rects[1].top == doctest::Approx(rects[0].top + 40));
    CHECK(b.range(3, 3).isEmpty());
}

TEST_CASE("in rtl text, a caret moves left as the offset grows") {
    Block b("שלום", 400, PrLayoutWhiteSpaceCollapse_Preserve, PrTextDirection_Rtl);
    PrRect box = b.f.bounds(b.text);
    // Each Hebrew letter is two bytes.
    CHECK(b.caret(0).left == doctest::Approx(box.right).epsilon(0.01));
    CHECK(b.caret(2).left < b.caret(0).left);
    CHECK(b.caret(4).left < b.caret(2).left);
    CHECK(b.caret(8).left == doctest::Approx(box.left).epsilon(0.01));
    // The nearest position to a point is found the same way.
    CHECK(b.at(PrVec2{box.right - 1, box.top + 5}) == 0);
    CHECK(b.at(PrVec2{box.left + 1, box.top + 5}) == 8);
}

TEST_CASE("on a vertical line, a caret lies across the line and moves down") {
    Block b("abc", 400, PrLayoutWhiteSpaceCollapse_Preserve, PrTextDirection_Ltr, PrLayoutWritingMode_VerticalRl);
    PrRect first = b.caret(0);
    CHECK(first.top == first.bottom);
    CHECK(first.right > first.left);
    CHECK(b.caret(1).top > first.top);
    CHECK(b.caret(3).top > b.caret(2).top);
}

TEST_CASE("a line's stops run along it, with a stop for each part where a level boundary divides the line") {
    // Three Latin letters and a space, then three Hebrew letters of two bytes each.
    Block b("abc \xd7\x90\xd7\x91\xd7\x92");
    PrLayoutLineStop stops[16];
    PrLayoutTextPosition at{b.text, 0};
    uint32_t count = prLayoutLineStops(b.f.tree, b.root, at, PrTextAffinity_Downstream, PrLayoutLineStep_Same, nullptr,
        nullptr, stops, 16);
    const uint32_t offsets[] = {0, 1, 2, 3, 4, 10, 8, 6, 4};
    REQUIRE(count == 9);
    for (uint32_t i = 0; i < count; ++i) {
        CHECK(stops[i].position.offset == offsets[i]);
        if (i > 0) {
            CHECK(stops[i].along >= stops[i - 1].along - 0.05f);
        }
    }
    // The boundary's offset stands with the Latin at one end of the Hebrew, and with the Hebrew at the other.
    CHECK(stops[4].affinity == PrTextAffinity_Upstream);
    CHECK(stops[8].affinity == PrTextAffinity_Downstream);
    CHECK(stops[8].along > stops[4].along);
    CHECK(prLayoutLineStops(b.f.tree, b.root, at, PrTextAffinity_Downstream, PrLayoutLineStep_Next, nullptr, nullptr, nullptr,
        0) == 0);
}

TEST_CASE("a text moved since the last layout into a box made in its old box's slot is not in the last layout") {
    Fixture f;
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(400);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, box);
    PrLayoutNode kept = f.text(f.element(root, block()), "kept");
    PrLayoutNode oldBox = f.element(root, block());
    PrLayoutNode moved = f.text(oldBox, "moved");
    f.layout(px(800, 600));

    // The text outlives its box. The placement that it keeps names the box's slot, which holds a new box, not laid out.
    prLayoutTreeRemove(f.tree, moved);
    prLayoutTreeErase(f.tree, oldBox);
    PrLayoutNode newBox = f.element(root, block());
    REQUIRE(uint32_t(newBox) == uint32_t(oldBox));
    prLayoutTreeInsert(f.tree, newBox, moved, kPrLayoutNodeNone);

    PrLayoutLineStop stops[16];
    CHECK(prLayoutLineStops(f.tree, root, PrLayoutTextPosition{kept, 0}, PrTextAffinity_Downstream,
        PrLayoutLineStep_Same, nullptr, nullptr, stops, 16) == 5);
    PrLayoutRect rect{};
    CHECK(!prLayoutNodeTextCaret(f.tree, moved, 0, PrTextAffinity_Downstream, PrLayoutCoordinates_Viewport,
        &rect));

    f.layout(px(800, 600));
    CHECK(prLayoutNodeTextCaret(f.tree, moved, 0, PrTextAffinity_Downstream, PrLayoutCoordinates_Viewport,
        &rect));
}

TEST_CASE("the position nearest a point: the nearer edge of the character under it, on the nearest line") {
    Block b("ab\n\ncd");
    PrRect a = b.caret(0);
    PrRect mid = b.caret(1);
    float y = (a.top + a.bottom) / 2;
    CHECK(b.at(PrVec2{a.left + 1, y}) == 0);
    CHECK(b.at(PrVec2{mid.left - 1, y}) == 1);
    CHECK(b.at(PrVec2{mid.left + 1, y}) == 1);
    // Past the end of a line, the end of it.
    CHECK(b.at(PrVec2{a.left + 300, y}) == 2);
    // On the line of the break alone, the break.
    CHECK(b.at(PrVec2{a.left + 300, y + 40}) == 3);
    // Below the last line, on that line.
    CHECK(b.at(PrVec2{a.left + 300, y + 400}) == 6);
}

TEST_CASE("a highlight fills its range's box behind the text, and paints the glyphs it covers in its color") {
    Block b("abcdef");
    PrLayoutHighlight highlight{.start = 2, .end = 4, .color = kRed, .background = kYellow};
    prLayoutNodeSetHighlights(b.f.tree, b.text, &highlight, 1);
    Painted painted = paintOf(b.f.tree);
    Array<PrRect> range = b.range(2, 4);
    REQUIRE(range.count() == 1);
    bool filled = false;
    for (const Painted::Fill& r : painted.rects)
        filled = filled || (sameColor(r.color, kYellow) && r.rect.left == doctest::Approx(range[0].left) &&
            r.rect.right == doctest::Approx(range[0].right));
    CHECK(filled);
    PrLayoutHighlight out[2];
    CHECK(prLayoutNodeHighlights(b.f.tree, b.text, out, 2) == 1);

    prLayoutNodeSetHighlights(b.f.tree, b.text, nullptr, 0);
    Painted plain = paintOf(b.f.tree);
    CHECK(plain.glyphColors.count() == 1);
    // The text before, inside and after the highlight, each clipped to its stretch.
    REQUIRE(painted.glyphColors.count() == 3);
    CHECK(sameColor(painted.glyphColors[1], kRed));
    CHECK(painted.clips == plain.clips + 3);
    CHECK(prLayoutNodeHighlights(b.f.tree, b.text, nullptr, 0) == 0);
}

TEST_CASE("the caret paints a bar 1 px wide at its position, over the text") {
    Block b("ab\n\ncd");
    PrLayoutCaret caret{.position = {b.text, 3}, .color = kBlue};
    prLayoutTreeSetCarets(b.f.tree, &caret, 1);
    Painted painted = paintOf(b.f.tree);
    PrRect at = b.caret(3);
    uint32_t bars = 0;
    for (const Painted::Fill& r : painted.rects) {
        if (!sameColor(r.color, kBlue))
            continue;
        ++bars;
        CHECK(r.rect.left == doctest::Approx(at.left));
        CHECK(r.rect.right == doctest::Approx(at.left + 1));
        CHECK(r.rect.top == doctest::Approx(at.top));
    }
    CHECK(bars == 1);
    PrLayoutCaret kept{};
    CHECK(prLayoutTreeCarets(b.f.tree, &kept, 1) == 1);
    CHECK(kept.position.offset == 3);

    // Moving the caret repaints the text it leaves and the text it comes to.
    caret.position.offset = 0;
    prLayoutTreeSetCarets(b.f.tree, &caret, 1);
    bars = 0;
    for (const Painted::Fill& r : paintOf(b.f.tree).rects) {
        if (sameColor(r.color, kBlue)) {
            ++bars;
            CHECK(r.rect.left == doctest::Approx(b.caret(0).left));
        }
    }
    CHECK(bars == 1);
    prLayoutTreeSetCarets(b.f.tree, nullptr, 0);
    CHECK(!prLayoutTreeCarets(b.f.tree, &kept, 1) == 1);
    for (const Painted::Fill& r : paintOf(b.f.tree).rects)
        CHECK(!sameColor(r.color, kBlue));
}

TEST_CASE("a tree paints each of its carets, and carets in one text share its recording") {
    Block b("ab\n\ncd");
    PrLayoutCaret carets[2] = {{.position = {b.text, 0}, .color = kBlue}, {.position = {b.text, 4}, .color = kBlue}};
    prLayoutTreeSetCarets(b.f.tree, carets, 2);
    CHECK(prLayoutTreeCarets(b.f.tree, nullptr, 0) == 2);
    uint32_t bars = 0;
    for (const Painted::Fill& r : paintOf(b.f.tree).rects) {
        if (!sameColor(r.color, kBlue))
            continue;
        CHECK(r.rect.top == doctest::Approx(bars == 0 ? b.caret(0).top : b.caret(4).top));
        ++bars;
    }
    CHECK(bars == 2);
    prLayoutTreeSetCarets(b.f.tree, carets, 1);
    bars = 0;
    for (const Painted::Fill& r : paintOf(b.f.tree).rects)
        bars += sameColor(r.color, kBlue) ? 1 : 0;
    CHECK(bars == 1);
}

TEST_CASE("a caret's change reaches no layout, and its blink records nothing") {
    Fixture f;
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    font.font = textFontOf(20);
    PrLayoutStyleIndex style = f.style(block(), nullptr, nullptr, &font);
    PrLayoutCaret caret{.color = kBlue};
    auto frame = [&]() {
        prLayoutTreeBeginFrame(f.tree);
        PrLayoutNode root = prLayoutTreeFrameElement(f.tree, kPrLayoutNodeNone, 0, style);
        caret.position.node = prLayoutTreeFrameText(f.tree, root, 0, "abcd");
        prLayoutTreeFrameSetCarets(f.tree, &caret, 1);
        PrLayoutViewport laid{.root = root, .extent = px(400, 400)};
        prLayoutTreeLayout(f.tree, &laid, nullptr, 0);
    };
    auto bars = [&]() {
        uint32_t count = 0;
        for (const Painted::Fill& r : paintOf(f.tree).rects)
            count += sameColor(r.color, kBlue) ? 1 : 0;
        return count;
    };
    frame();
    frame();
    CHECK(bars() == 1);

    prLayoutTreeSetCaretsHidden(f.tree, true);
    frame();
    PrLayoutTreeStats laidOut = prLayoutTreeStats(f.tree);
    CHECK(laidOut.blocksLaidOut == 0);
    CHECK(laidOut.linesLaidOut == 0);
    CHECK(laidOut.inlinesShaped == 0);
    CHECK(!prLayoutTreeSceneIsCurrent(f.tree));
    CHECK(bars() == 0);
    PrLayoutTreeStats painted = prLayoutTreeStats(f.tree);
    CHECK(painted.layersRecorded == 0);
    CHECK(painted.subtreesRecorded == 0);
    PrLayoutTreeDifference difference{};
    CHECK(prLayoutTreeVerify(f.tree, &difference));

    prLayoutTreeSetCaretsHidden(f.tree, false);
    frame();
    CHECK(bars() == 1);
    CHECK(prLayoutTreeStats(f.tree).layersRecorded == 0);

    // A move records again, and still lays nothing out.
    caret.position.offset = 2;
    frame();
    laidOut = prLayoutTreeStats(f.tree);
    CHECK(laidOut.blocksLaidOut == 0);
    CHECK(laidOut.linesLaidOut == 0);
    CHECK(bars() == 1);
}

TEST_CASE("a caret is no embed that a scene reports") {
    Block b("abcd");
    PrLayoutCaret caret{.position = {b.text, 1}, .color = kBlue};
    prLayoutTreeSetCarets(b.f.tree, &caret, 1);
    const PrLayoutScene* scene = prLayoutTreeScene(b.f.tree);
    CHECK(prLayoutSceneEmbeds(scene, nullptr, 0) == 0);
    prLayoutSceneRelease(scene);
}

TEST_CASE("a frame's highlights and caret last until a frame that does not set them") {
    Fixture f;
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    font.font = textFontOf(20);
    PrLayoutStyleIndex style = f.style(block(), nullptr, nullptr, &font);
    PrLayoutHighlight highlight{.start = 0, .end = 2, .background = kYellow};
    PrLayoutNode text = kPrLayoutNodeNone;
    auto frame = [&](bool marks) {
        prLayoutTreeBeginFrame(f.tree);
        PrLayoutNode root = prLayoutTreeFrameElement(f.tree, kPrLayoutNodeNone, 0, style);
        text = prLayoutTreeFrameText(f.tree, root, 0, "abcd");
        if (marks) {
            prLayoutTreeFrameSetHighlights(f.tree, text, &highlight, 1);
            PrLayoutCaret caret{.position = {text, 1}, .color = kBlue};
            prLayoutTreeFrameSetCarets(f.tree, &caret, 1);
        }
        PrLayoutViewport laid{.root = root, .extent = px(400, 400)};
        prLayoutTreeLayout(f.tree, &laid, nullptr, 0);
    };
    frame(true);
    frame(true);
    PrLayoutCaret caret{};
    CHECK(prLayoutNodeHighlights(f.tree, text, nullptr, 0) == 1);
    CHECK(prLayoutTreeCarets(f.tree, &caret, 1) == 1);
    frame(false);
    CHECK(prLayoutNodeHighlights(f.tree, text, nullptr, 0) == 0);
    CHECK(!prLayoutTreeCarets(f.tree, &caret, 1) == 1);
}

TEST_CASE("rendered text: white space is processed, and removed only at the edges of a line") {
    auto renderedOf = [](const char* value, PrLayoutWhiteSpaceCollapse collapse, float width = 400) {
        Block b(value, width, collapse);
        return String::adopt(prLayoutNodeRenderedText(b.f.tree, b.root, nullptr));
    };
    CHECK(renderedOf("  a  \n b  ", PrLayoutWhiteSpaceCollapse_Collapse) == "a b");
    CHECK(renderedOf("  a  \n b  ", PrLayoutWhiteSpaceCollapse_Preserve) == "  a  \n b  ");
    CHECK(renderedOf(" a \n b ", PrLayoutWhiteSpaceCollapse_PreserveBreaks) == "a\nb");
    // A line that wraps keeps its collapsible space.
    CHECK(renderedOf("aaaa bbbb", PrLayoutWhiteSpaceCollapse_Collapse, 60) == "aaaa bbbb");
}

// Two paragraphs, the first holding "one " and a span of "two  three" in upper case, the second "four", in 20px Arimo
// that collapses white space.
struct Paragraphs {
    Fixture f;
    PrLayoutNode root = kPrLayoutNodeNone;
    PrLayoutNode one = kPrLayoutNodeNone;
    PrLayoutNode two = kPrLayoutNodeNone;
    PrLayoutNode four = kPrLayoutNodeNone;

    Paragraphs() {
        PrLayoutFontStyle font = prLayoutFontStyleDefault();
        font.font = textFontOf(20);
        font.lineHeight = prLayoutLineHeightPx(40);
        PrLayoutFontStyle upper = font;
        upper.textTransform = PrTextTransform_Uppercase;
        root = f.element(kPrLayoutNodeNone, block(), nullptr, nullptr, &font);
        PrLayoutNode first = f.element(root, block(), nullptr, nullptr, &font);
        one = f.text(first, "one ");
        two = f.text(f.element(first, inlineBox(), nullptr, nullptr, &upper), "two  three");
        four = f.text(f.element(root, block(), nullptr, nullptr, &font), "four");
        f.layout(px(800, 600));
    }

    String between(PrLayoutTextPosition start, PrLayoutTextPosition end, const PrLayoutNodeFilter* PR_NULLABLE filter = nullptr) {
        return String::adopt(prLayoutRangeRenderedText(f.tree, root, start, end, filter));
    }
};

TEST_CASE("the rendered text of a range takes the processed text between its ends, and what separates boxes") {
    Paragraphs p;
    CHECK(p.between({p.one, 0}, {p.four, 4}) == "one TWO THREE\nfour");
    CHECK(p.between({p.one, 2}, {p.two, 3}) == "e TWO");
    // Collapsed white space stands for the first space of its run.
    CHECK(p.between({p.two, 3}, {p.two, 10}) == " THREE");
    CHECK(p.between({p.two, 4}, {p.two, 10}) == "THREE");
    CHECK(p.between({p.two, 5}, {p.four, 2}) == "THREE\nfo");
    CHECK(p.between({p.two, 2}, {p.two, 2}) == "");
    // A position outside the root's text reads nothing.
    CHECK(p.between({p.root, 0}, {p.four, 2}) == "");
}

TEST_CASE("a filter leaves text nodes out of rendered text, of positions near a point, and of the steps between nodes") {
    Paragraphs p;
    struct Skipped {
        PrLayoutNode node;
    } skipped{p.two};
    PrLayoutNodeFilter filter{
        .context = &skipped,
        .skips = [](void* PR_NULLABLE context, PrLayoutNode node) { return static_cast<Skipped*>(context)->node == node; },
    };
    // The space before a node left out is no longer at the end of its line, so it stays.
    CHECK(String::adopt(prLayoutNodeRenderedText(p.f.tree, p.root, &filter)) == "one \nfour");
    // A range that ends in a node left out ends there, and one that starts in it starts there.
    CHECK(p.between({p.one, 0}, {p.two, 5}, &filter) == "one ");
    CHECK(p.between({p.two, 5}, {p.four, 4}, &filter) == "four");

    PrRect span = p.f.bounds(p.two);
    PrVec2 inSpan{(span.left + span.right) / 2, (span.top + span.bottom) / 2};
    PrLayoutTextPosition position{};
    REQUIRE(prLayoutTextPositionFromPoint(p.f.tree, p.root, prLayoutVecFromPx(inSpan), PrLayoutCoordinates_Layout,
        nullptr, &position));
    CHECK(position.node == p.two);
    REQUIRE(prLayoutTextPositionFromPoint(p.f.tree, p.root, prLayoutVecFromPx(inSpan), PrLayoutCoordinates_Layout,
        &filter, &position));
    CHECK(position.node == p.one);
    CHECK(position.offset == 4);

    bool contiguous = false;
    CHECK(prLayoutNodeTextNext(p.f.tree, p.root, p.one, &filter, &contiguous) == p.four);
    CHECK(!contiguous);
    CHECK(prLayoutNodeTextNext(p.f.tree, p.root, p.one, nullptr, &contiguous) == p.two);
    CHECK(contiguous);
    // From a node that is not text, the first text node in it, which nothing joins to it.
    CHECK(prLayoutNodeTextNext(p.f.tree, p.root, p.root, &filter, &contiguous) == p.one);
    CHECK(!contiguous);
}

TEST_CASE("nodes are ordered as preorder visits them: a node before its descendants, and siblings in turn") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode a = f.element(root, block());
    PrLayoutNode a1 = f.text(a, "a1");
    PrLayoutNode a2 = f.element(a, block());
    PrLayoutNode a21 = f.text(a2, "a21");
    PrLayoutNode b = f.element(root, block());
    PrLayoutNode c = f.element(root, block());
    PrLayoutNode c1 = f.text(c, "c1");
    f.layout(px(400, 400));
    const PrLayoutNode preorder[] = {root, a, a1, a2, a21, b, c, c1};
    for (uint32_t i = 0; i < 8; ++i) {
        for (uint32_t j = 0; j < 8; ++j) {
            CAPTURE(i);
            CAPTURE(j);
            int32_t order = prLayoutNodeOrder(f.tree, preorder[i], preorder[j]);
            CHECK((i < j ? order < 0 : i > j ? order > 0 : order == 0));
        }
    }
}
