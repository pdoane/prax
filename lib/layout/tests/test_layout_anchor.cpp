#include "pr/layout_query.h"
#include "pr/layout_scene.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"

#include "layout/tests/layout_fixture.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// Scroll anchoring (css-scroll-anchoring-1): what a layout does to the offsets of scrolled containers as content moves.
// Each case is a document of 100px blocks in a viewport 100px wide and 200px tall.

float viewportY(Fixture& f) {
    return prLayoutUnitToPx(prLayoutNodeScroll(f.tree, kPrLayoutNodeNone).y);
}

Array<PrLayoutScrollAdjustment> taken(PrLayoutTree* tree) {
    Array<PrLayoutScrollAdjustment> moves(8);
    moves.resize(prLayoutTreeTakeScrollAdjustments(tree, moves.data(), moves.count()));
    return moves;
}

// A document of `count` blocks of 100px, whose blocks it writes to `out`.
PrLayoutNode blocks(Fixture& f, uint32_t count, Array<PrLayoutNode>& out) {
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    for (uint32_t i = 0; i < count; ++i)
        out.push(f.element(root, block(100)));
    return root;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("growth above what the viewport shows moves the offset by as much, and the move is reported") {
    Fixture f;
    Array<PrLayoutNode> b;
    blocks(f, 10, b);
    f.layout(px(100, 200));
    prLayoutNodeSetScroll(f.tree, kPrLayoutNodeNone, px(0, 250));
    prLayoutNodeSetStyle(f.tree, b[0], f.style(block(160)));
    f.layout(px(100, 200));
    CHECK(viewportY(f) == 310);
    // The block at the top of what showed is still where it was on screen.
    CHECK(f.bounds(b[3]).top == doctest::Approx(50));
    Array<PrLayoutScrollAdjustment> moves = taken(f.tree);
    REQUIRE(moves.count() == 1);
    CHECK(moves[0].node == kPrLayoutNodeNone);
    CHECK(prLayoutUnitToPx(moves[0].delta.y) == 60);
    CHECK(taken(f.tree).isEmpty());
    // The scene that follows carries the move, and the one after it carries none.
    const PrLayoutScene* scene = prLayoutTreeScene(f.tree);
    PrLayoutScrollAdjustment carried{};
    CHECK(prLayoutSceneScrollAdjustments(scene, &carried, 1) == 1);
    CHECK(prLayoutUnitToPx(carried.delta.y) == 60);
    prLayoutSceneRelease(scene);
    prLayoutNodeSetStyle(f.tree, b[9], f.style(block(120)));
    f.layout(px(100, 200));
    scene = prLayoutTreeScene(f.tree);
    CHECK(prLayoutSceneScrollAdjustments(scene, nullptr, 0) == 0);
    prLayoutSceneRelease(scene);
    CHECK(verified(f.tree));
}

TEST_CASE("the examination goes on past an empty box that holds children, to the content after it") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode empty = f.element(root, block(0));
    f.element(empty, block(0));
    PrLayoutNode content = f.element(root, block());
    Array<PrLayoutNode> b;
    for (uint32_t i = 0; i < 10; ++i)
        b.push(f.element(content, block(100)));
    f.layout(px(100, 200));
    prLayoutNodeSetScroll(f.tree, kPrLayoutNodeNone, px(0, 250));
    prLayoutNodeSetStyle(f.tree, b[0], f.style(block(160)));
    f.layout(px(100, 200));
    CHECK(viewportY(f) == 310);
}

TEST_CASE("growth below, a document at its origin, and a layout with nothing to lay out move nothing") {
    Fixture f;
    Array<PrLayoutNode> b;
    blocks(f, 10, b);
    f.layout(px(100, 200));
    // At the origin, content grows beneath the reader.
    prLayoutNodeSetStyle(f.tree, b[0], f.style(block(150)));
    f.layout(px(100, 200));
    CHECK(viewportY(f) == 0);
    prLayoutNodeSetScroll(f.tree, kPrLayoutNodeNone, px(0, 250));
    prLayoutNodeSetStyle(f.tree, b[8], f.style(block(150)));
    f.layout(px(100, 200));
    CHECK(viewportY(f) == 250);
    f.layout(px(100, 200));
    CHECK(viewportY(f) == 250);
    CHECK(taken(f.tree).isEmpty());
}

TEST_CASE("a replaced anchor keeps its place, and a new anchor is chosen once the old one is erased") {
    Fixture f;
    Array<PrLayoutNode> b;
    PrLayoutNode root = blocks(f, 10, b);
    f.layout(px(100, 200));
    prLayoutNodeSetScroll(f.tree, kPrLayoutNodeNone, px(0, 300));
    // The block at the top of what shows is the anchor. Replacing it with one of the same height moves nothing.
    prLayoutTreeErase(f.tree, b[3]);
    PrLayoutNode again = prLayoutNodeCreateElement(f.tree, kPrLayoutNodeNone, f.style(block(100)));
    prLayoutTreeInsert(f.tree, root, again, b[4]);
    f.layout(px(100, 200));
    CHECK(viewportY(f) == 300);
    // The replacement, laid out now, is the anchor that the next change above it moves.
    prLayoutNodeSetStyle(f.tree, b[1], f.style(block(130)));
    f.layout(px(100, 200));
    CHECK(viewportY(f) == 330);
    CHECK(f.bounds(again).top == doctest::Approx(0));
}

TEST_CASE("overflow-anchor: none on the container or on the anchor's subtree keeps the offset") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scroller = block(200);
    scroller.overflowY = PrLayoutOverflow_Scroll;
    PrLayoutNode s = f.element(root, scroller);
    PrLayoutNode first = f.element(s, block(100));
    PrLayoutBoxStyle optedOut = block();
    optedOut.overflowAnchor = PrLayoutOverflowAnchor_None;
    PrLayoutNode wrap = f.element(s, block());
    for (uint32_t i = 0; i < 5; ++i)
        f.element(wrap, block(100));
    f.layout(px(100, 400));
    prLayoutNodeSetScroll(f.tree, s, px(0, 150));
    prLayoutNodeSetStyle(f.tree, first, f.style(block(120)));
    f.layout(px(100, 400));
    CHECK(prLayoutUnitToPx(prLayoutNodeScroll(f.tree, s).y) == 170);
    // With the subtree opted out, nothing in it is an anchor.
    prLayoutNodeSetStyle(f.tree, wrap, f.style(optedOut));
    prLayoutNodeSetScroll(f.tree, s, px(0, 150));
    prLayoutNodeSetStyle(f.tree, first, f.style(block(140)));
    f.layout(px(100, 400));
    CHECK(prLayoutUnitToPx(prLayoutNodeScroll(f.tree, s).y) == 150);
    // And with the container opted out, it has no anchor.
    prLayoutNodeSetStyle(f.tree, wrap, f.style(block()));
    PrLayoutBoxStyle quiet = scroller;
    quiet.overflowAnchor = PrLayoutOverflowAnchor_None;
    prLayoutNodeSetStyle(f.tree, s, f.style(quiet));
    f.layout(px(100, 400));
    prLayoutNodeSetScroll(f.tree, s, px(0, 150));
    prLayoutNodeSetStyle(f.tree, first, f.style(block(100)));
    f.layout(px(100, 400));
    CHECK(prLayoutUnitToPx(prLayoutNodeScroll(f.tree, s).y) == 150);
}

TEST_CASE("a scrolled box that stops scrolling and loses a child has no anchor at the next layout") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scroller = block(200);
    scroller.overflowY = PrLayoutOverflow_Scroll;
    PrLayoutNode s = f.element(root, scroller);
    Array<PrLayoutNode> b;
    for (uint32_t i = 0; i < 10; ++i)
        b.push(f.element(s, block(100)));
    f.layout(px(100, 400));
    prLayoutNodeSetScroll(f.tree, s, px(0, 250));
    f.layout(px(100, 400));
    // The box is no scroll container now, and the fragments of the last layout still name the erased child.
    prLayoutNodeSetStyle(f.tree, s, f.style(block(200)));
    prLayoutTreeErase(f.tree, b[3]);
    f.layout(px(100, 400));
    CHECK(taken(f.tree).isEmpty());
    CHECK(f.bounds(b[4]).top == doctest::Approx(300));
    CHECK(verified(f.tree));
}

TEST_CASE("a change of size on the path from the anchor to its container suppresses the adjustment, in the same viewport") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode before = f.element(root, block(100));
    PrLayoutNode wrap = f.element(root, block());
    for (uint32_t i = 0; i < 5; ++i)
        f.element(wrap, block(100));
    f.layout(px(100, 200));
    prLayoutNodeSetScroll(f.tree, kPrLayoutNodeNone, px(0, 250));
    // The wrapper's margin moves the anchor inside it, and suppresses the adjustment
    // (css-scroll-anchoring-1/#suppression-triggers).
    PrLayoutBoxStyle margined = block();
    setMargins(margined, 40, 0);
    prLayoutNodeSetStyle(f.tree, wrap, f.style(margined));
    f.layout(px(100, 200));
    CHECK(viewportY(f) == 250);
    // A change off the path adjusts again, once a new anchor is chosen.
    prLayoutNodeSetStyle(f.tree, before, f.style(block(150)));
    f.layout(px(100, 200));
    CHECK(viewportY(f) == 300);
    // In a new viewport extent, as a page's media queries change its margins, the same change adjusts.
    setMargins(margined, 70, 0);
    prLayoutNodeSetStyle(f.tree, wrap, f.style(margined));
    f.layout(px(100, 300));
    CHECK(viewportY(f) == 330);
}

TEST_CASE("a narrower viewport keeps the reader at the same text, which wraps onto more lines above it") {
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode first = f.element(root, block());
    f.text(first, "one two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen");
    PrLayoutNode marker = f.element(root, block(50));
    f.element(root, block(2000));
    f.layout(px(400, 200));
    float before = f.bounds(marker).top + viewportY(f);
    // The marker is the first box that shows, so it is the anchor. Were the text above partly in view, the text would
    // be the anchor, whose block-start edge stays put as it wraps.
    prLayoutNodeSetScroll(f.tree, kPrLayoutNodeNone, px(0, before));
    f.layout(px(400, 200));
    CHECK(f.bounds(marker).top == doctest::Approx(0));
    f.layout(px(150, 200));
    CHECK(f.bounds(marker).top + viewportY(f) > before);
    CHECK(f.bounds(marker).top == doctest::Approx(0));
    CHECK(verified(f.tree));
}

TEST_CASE("a vertical-rl document is anchored from its right edge, and a narrower viewport keeps its offset") {
    Fixture f;
    PrLayoutFontStyle vertical = prLayoutFontStyleDefault();
    vertical.writingMode = PrLayoutWritingMode_VerticalRl;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block(), nullptr, nullptr, &vertical);
    PrLayoutBoxStyle column = block();
    column.width = prLayoutLengthPx(100);
    PrLayoutNode first = f.element(root, column, nullptr, nullptr, &vertical);
    f.element(root, column, nullptr, nullptr, &vertical);
    PrLayoutBoxStyle rest = block();
    rest.width = prLayoutLengthPx(1000);
    f.element(root, rest, nullptr, nullptr, &vertical);
    f.layout(px(300, 100));
    prLayoutNodeSetScroll(f.tree, kPrLayoutNodeNone, px(-100, 0));
    f.layout(px(300, 100));
    f.layout(px(100, 100));
    CHECK(prLayoutUnitToPx(prLayoutNodeScroll(f.tree, kPrLayoutNodeNone).x) == -100);
    // Growth at the block start, on the right, moves the offset left.
    column.width = prLayoutLengthPx(130);
    prLayoutNodeSetStyle(f.tree, first, f.style(column, nullptr, nullptr, &vertical));
    f.layout(px(100, 100));
    CHECK(prLayoutUnitToPx(prLayoutNodeScroll(f.tree, kPrLayoutNodeNone).x) == -130);
}

TEST_CASE("a box's bounds for anchoring hold the boxes out of flow in it that a box around it holds") {
    // The root and its empty child show nothing of their own at the offset, but hold a box out of flow that the
    // viewport holds, which holds the anchor.
    Fixture f;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    f.element(root, block(10));
    PrLayoutNode empty = f.element(root, block(0));
    PrLayoutBoxStyle placed = block(1200);
    placed.position = PrLayoutPosition_Absolute;
    placed.inset[PrRectSide_Left] = prLayoutLengthPx(0);
    placed.inset[PrRectSide_Top] = prLayoutLengthPx(50);
    placed.width = prLayoutLengthPx(100);
    PrLayoutNode out = f.element(empty, placed);
    PrLayoutNode changer = f.element(out, block(0));
    PrLayoutNode anchor = f.element(out, block(100));
    f.layout(px(100, 200));
    prLayoutNodeSetScroll(f.tree, kPrLayoutNodeNone, px(0, 120));
    prLayoutNodeSetStyle(f.tree, changer, f.style(block(100)));
    f.layout(px(100, 200));
    CHECK(viewportY(f) == 220);
    CHECK(f.bounds(anchor).top == doctest::Approx(-70));
    CHECK(verified(f.tree));
}

TEST_CASE("the element that the user edits is the anchor while it shows, though content before it shows too") {
    Fixture f;
    Array<PrLayoutNode> b;
    blocks(f, 10, b);
    f.layout(px(100, 200));
    prLayoutNodeSetScroll(f.tree, kPrLayoutNodeNone, px(0, 150));
    prLayoutTreeSetEdited(f.tree, b[3]);
    // Growth between the block at the top of what shows and the edited block keeps the edited block in place.
    prLayoutNodeSetStyle(f.tree, b[2], f.style(block(160)));
    f.layout(px(100, 200));
    CHECK(viewportY(f) == 210);
    CHECK(f.bounds(b[3]).top == doctest::Approx(150));
    // An edited block that does not show is no anchor, and the block at the top of what shows is.
    prLayoutNodeSetScroll(f.tree, kPrLayoutNodeNone, px(0, 450));
    prLayoutTreeSetEdited(f.tree, b[0]);
    prLayoutNodeSetStyle(f.tree, b[0], f.style(block(120)));
    f.layout(px(100, 200));
    CHECK(viewportY(f) == 470);
    CHECK(verified(f.tree));
}

TEST_CASE("an anchor is chosen in the scrollport inset by the scroll padding of its container") {
    Fixture f;
    PrLayoutStyle record = prLayoutStyleDefault();
    PrLayoutBoxStyle box = block();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
    PrLayoutScrollStyle scroll = prLayoutScrollStyleDefault();
    scroll.padding[PrRectSide_Top] = prLayoutLengthPercent(50);
    record.groups[PrLayoutGroup_Scroll] = prLayoutScrollStyleIntern(f.tree, &scroll);
    PrLayoutNode root = prLayoutNodeCreateElement(f.tree, kPrLayoutNodeNone, prLayoutStyleIntern(f.tree, &record));
    f.root = root;
    Array<PrLayoutNode> b;
    for (uint32_t i = 0; i < 10; ++i)
        b.push(f.element(root, block(100)));
    f.layout(px(100, 200));
    PrLayoutUnit padding[PrRectSide_Count] = {};
    REQUIRE(prLayoutNodeScrollPadding(f.tree, kPrLayoutNodeNone, padding));
    CHECK(prLayoutUnitToPx(padding[PrRectSide_Top]) == 100);
    // The first block shows at the top of the scrollport, under its padding, and the second is the anchor.
    prLayoutNodeSetScroll(f.tree, kPrLayoutNodeNone, px(0, 50));
    prLayoutNodeSetStyle(f.tree, b[0], f.style(block(130)));
    f.layout(px(100, 200));
    CHECK(viewportY(f) == 80);
    CHECK(verified(f.tree));
}
