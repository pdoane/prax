// Fragmentation and multi-column layout. Each stage is a multi-column container 420px wide, whose columns are 200px
// wide with a gap of 20px unless a case says otherwise, and each edge is measured from the container's border box.

#include "pr/layout_style.h"
#include "pr/layout_tree.h"

#include "layout/tests/layout_fixture.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// A multi-column container in a root, with everything in a font of size 0, so that lines are only as tall as what is on
// them.
struct Stage {
    Fixture f;
    PrLayoutNode root = kPrLayoutNodeNone;
    PrLayoutNode container = kPrLayoutNodeNone;

    explicit Stage(PrLayoutFragmentationStyle columns = counted(2), float height = -1, float gap = 20) {
        root = add(kPrLayoutNodeNone, block());
        PrLayoutBoxStyle box = block();
        box.width = prLayoutLengthPx(420);
        if (height >= 0)
            box.height = prLayoutLengthPx(height);
        PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
        flex.columnGap = prLayoutLengthPx(gap);
        container = add(root, box, &columns, &flex);
    }

    // Returns the group of a multi-column container of `count` columns.
    static PrLayoutFragmentationStyle counted(uint16_t count) {
        PrLayoutFragmentationStyle columns = prLayoutFragmentationStyleDefault();
        columns.columnCount = count;
        return columns;
    }

    static PrLayoutFontStyle font0() {
        PrLayoutFontStyle font = prLayoutFontStyleDefault();
        font.font = textFontOf(0);
        return font;
    }

    // Creates an element under `parent` with the groups given.
    PrLayoutNode add(PrLayoutNode parent, const PrLayoutBoxStyle& box,
            const PrLayoutFragmentationStyle* PR_NULLABLE fragmentation = nullptr,
            const PrLayoutFlexStyle* PR_NULLABLE flex = nullptr, const PrLayoutDecorationStyle* PR_NULLABLE decoration = nullptr,
            const PrLayoutFontStyle* PR_NULLABLE font = nullptr) {
        PrLayoutStyle record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
        PrLayoutFontStyle zero = font0();
        record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(f.tree, font != nullptr ? font : &zero);
        if (fragmentation != nullptr)
            record.groups[PrLayoutGroup_Table] = fragmentationGroup(f.tree, *fragmentation);
        if (flex != nullptr)
            record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(f.tree, flex);
        if (decoration != nullptr)
            record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(f.tree, decoration);
        PrLayoutNode node = prLayoutNodeCreateElement(f.tree, parent, prLayoutStyleIntern(f.tree, &record));
        if (parent == kPrLayoutNodeNone)
            f.root = node;
        return node;
    }

    // Creates a replaced block `height` tall under `parent`, with the fragmentation values given and a block-end margin
    // of `marginEnd`. A replaced box is monolithic, so it goes whole in one column, whereas a block of a fixed height
    // breaks wherever a column ends.
    PrLayoutNode box(PrLayoutNode parent, float height, const PrLayoutFragmentationStyle* PR_NULLABLE fragmentation = nullptr,
            float marginEnd = 0) {
        PrLayoutStyle record = prLayoutStyleDefault();
        PrLayoutBoxStyle box = block(height);
        box.width = prLayoutLengthPx(100);
        setMargins(box, 0, marginEnd);
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
        if (fragmentation != nullptr)
            record.groups[PrLayoutGroup_Table] = fragmentationGroup(f.tree, *fragmentation);
        PrLayoutNode node = prLayoutNodeCreateReplaced(f.tree, parent, prLayoutStyleIntern(f.tree, &record));
        prLayoutNodeSetNaturalSize(f.tree, node, natural(100, height));
        return node;
    }

    // Creates a word `width` by `height` under `parent`, and a space after it, which has no width.
    PrLayoutNode word(PrLayoutNode parent, float width, float height = 20) {
        PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
        box.display = PrLayoutDisplay_InlineBlock;
        box.width = prLayoutLengthPx(width);
        box.height = prLayoutLengthPx(height);
        PrLayoutNode node = add(parent, box);
        f.text(parent, " ");
        return node;
    }

    void layout(float width = 800, float height = 600) {
        f.layout(px(width, height));
        CHECK(verified(f.tree));
    }

    PrRect at(PrLayoutNode node) {
        PrRect stage = f.bounds(container);
        PrRect rect = f.bounds(node);
        return PrRect{rect.left - stage.left, rect.top - stage.top, rect.right - stage.left, rect.bottom - stage.top};
    }
    double top(PrLayoutNode node) { return double(at(node).top); }
    double left(PrLayoutNode node) { return double(at(node).left); }
    double height(PrLayoutNode node) { return double(at(node).bottom - at(node).top); }

    // Sets `out` to the boxes of `node` from the stage's corner, at most `max` of them, and returns how many it has.
    uint32_t pieces(PrLayoutNode node, PrRect* out, uint32_t max) {
        PrLayoutRect boxes[16];
        uint32_t count = prLayoutNodeBoxes(f.tree, node, PrLayoutCoordinates_Viewport, boxes, 16);
        PrRect stage = f.bounds(container);
        for (uint32_t i = 0; i < count && i < max && i < 16; ++i) {
            PrRect r = prLayoutRectToPx(boxes[i]);
            out[i] = PrRect{r.left - stage.left, r.top - stage.top, r.right - stage.left, r.bottom - stage.top};
        }
        return count;
    }

    // Returns a multi-column container of three columns 140 px wide and 100 px tall, which content fills in turn.
    static Stage filled() {
        PrLayoutFragmentationStyle columns = counted(3);
        columns.columnFill = PrLayoutColumnFill_Auto;
        return Stage(columns, 100, 0);
    }
};

// Checks that `rect` is a box `height` tall at `left`, `top` on the stage.
void checkPiece(PrRect rect, float left, float top, float height) {
    CHECK(rect.left == left);
    CHECK(rect.top == top);
    CHECK(rect.bottom - rect.top == height);
}

// Returns fragmentation values whose break-before is `value`.
PrLayoutFragmentationStyle before(PrLayoutBreak value) {
    PrLayoutFragmentationStyle fragmentation = prLayoutFragmentationStyleDefault();
    fragmentation.breakBefore = value;
    return fragmentation;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a multi-column container balances its blocks over its columns") {
    Stage s;
    PrLayoutNode blocks[4];
    for (PrLayoutNode& b : blocks)
        b = s.box(s.container, 50);
    s.layout();
    CHECK(s.height(s.container) == 100);
    CHECK(s.left(blocks[0]) == 0);
    CHECK(s.top(blocks[1]) == 50);
    CHECK(s.left(blocks[2]) == 220);
    CHECK(s.top(blocks[2]) == 0);
    CHECK(s.left(blocks[3]) == 220);
    CHECK(s.top(blocks[3]) == 50);
}

TEST_CASE("a multi-column container establishes a block formatting context, which avoids the floats before it") {
    Stage s;
    PrLayoutBoxStyle floated = block(50);
    floated.width = prLayoutLengthPx(100);
    floated.floating = PrLayoutFloat_Left;
    PrLayoutNode before = prLayoutNodeCreateElement(s.f.tree, kPrLayoutNodeNone, s.f.style(floated));
    prLayoutTreeInsert(s.f.tree, s.root, before, s.container);
    PrLayoutNode blocks[2] = {s.box(s.container, 50), s.box(s.container, 50)};
    s.layout();
    CHECK(double(s.f.bounds(s.container).left) == 100);
    CHECK(double(s.f.bounds(s.container).top) == 0);
    CHECK(s.left(blocks[1]) == 220);
    CHECK(s.height(s.container) == 50);
}

TEST_CASE("column-width finds the number of columns that fit, which share the room") {
    PrLayoutFragmentationStyle columns = prLayoutFragmentationStyleDefault();
    columns.columnWidth = prLayoutLengthPx(120);
    Stage s(columns, -1, 30);
    PrLayoutNode blocks[3];
    for (PrLayoutNode& b : blocks)
        b = s.box(s.container, 40);
    s.layout();
    // Three columns of 120px and two gaps of 30px fit in 420px, and each column is (420 - 60) / 3 wide.
    CHECK(s.height(s.container) == 40);
    CHECK(s.left(blocks[1]) == 150);
    CHECK(s.left(blocks[2]) == 300);
    CHECK(double(s.at(blocks[2]).right) == 400);
}

TEST_CASE("a box that a column break crosses has a piece in each column, and its placement is the first") {
    Stage s;
    PrLayoutNode parent = s.add(s.container, block());
    PrLayoutNode children[4];
    for (PrLayoutNode& c : children)
        c = s.box(parent, 50);
    s.layout();
    CHECK(s.height(s.container) == 100);
    CHECK(s.top(children[1]) == 50);
    CHECK(s.left(children[2]) == 220);
    CHECK(s.top(children[2]) == 0);
    CHECK(s.top(children[3]) == 50);
    // The first piece fills its column.
    CHECK(s.height(parent) == 100);
    CHECK(s.left(parent) == 0);
}

TEST_CASE("a box that a column break crosses has a box in each column, inside a box that the break crosses too") {
    Stage s;
    PrLayoutNode outer = s.add(s.container, block());
    PrLayoutNode inner = s.add(outer, block());
    PrLayoutNode children[4];
    for (PrLayoutNode& c : children)
        c = s.box(inner, 50);
    s.layout();
    PrRect stage = s.f.bounds(s.container);
    const PrLayoutNode nodes[] = {outer, inner};
    for (PrLayoutNode node : nodes) {
        PrLayoutRect boxes[3];
        REQUIRE(prLayoutNodeBoxes(s.f.tree, node, PrLayoutCoordinates_Viewport, boxes, 3) == 2);
        PrRect first = prLayoutRectToPx(boxes[0]);
        PrRect second = prLayoutRectToPx(boxes[1]);
        CHECK(double(first.left - stage.left) == 0);
        CHECK(double(first.bottom - stage.top) == 100);
        CHECK(double(second.left - stage.left) == 220);
        CHECK(double(second.top - stage.top) == 0);
        CHECK(double(second.bottom - stage.top) == 100);
        // The bounds cover every box.
        CHECK(double(s.at(node).right) == 420);
    }
    CHECK(prLayoutNodeBoxes(s.f.tree, children[2], PrLayoutCoordinates_Viewport, nullptr, 0) == 1);
}

TEST_CASE("a forced column break starts a new column, and balancing keeps it") {
    Stage s;
    PrLayoutFragmentationStyle column = before(PrLayoutBreak_Column);
    PrLayoutNode first = s.box(s.container, 50);
    PrLayoutNode second = s.box(s.container, 50, &column);
    PrLayoutNode third = s.box(s.container, 50);
    s.layout();
    CHECK(s.top(first) == 0);
    CHECK(s.left(second) == 220);
    CHECK(s.top(second) == 0);
    CHECK(s.left(third) == 220);
    CHECK(s.top(third) == 50);
    CHECK(s.height(s.container) == 100);
}

TEST_CASE("a forced column break inside a box that establishes a formatting context breaks the box there") {
    // A flow root and a box with layout containment each establish a formatting context of their own, and fit their
    // column whole, but break where a column break is forced inside them.
    const bool contains[] = {false, true};
    for (bool contained : contains) {
        Stage s;
        PrLayoutBoxStyle root = block();
        if (contained)
            root.containLayout = 1;
        else
            root.display = PrLayoutDisplay_FlowRoot;
        PrLayoutNode wrapper = s.add(s.container, root);
        PrLayoutFragmentationStyle column = before(PrLayoutBreak_Column);
        PrLayoutNode first = s.box(wrapper, 30);
        PrLayoutNode second = s.box(wrapper, 30, &column);
        s.layout();
        CHECK(s.left(first) == 0);
        CHECK(s.left(second) == 220);
        CHECK(s.top(second) == 0);
    }
}

TEST_CASE("a page break does not break a column") {
    Stage s;
    PrLayoutFragmentationStyle page = before(PrLayoutBreak_Page);
    PrLayoutNode blocks[2] = {s.box(s.container, 50), s.box(s.container, 50, &page)};
    s.layout();
    CHECK(s.left(blocks[1]) == 220);
    CHECK(s.height(s.container) == 50);
}

TEST_CASE("break-inside avoid moves a box to the next column whole") {
    Stage s;
    PrLayoutFragmentationStyle avoid = prLayoutFragmentationStyleDefault();
    avoid.breakInside = PrLayoutBreakInside_Avoid;
    PrLayoutNode first = s.box(s.container, 60);
    PrLayoutNode kept = s.add(s.container, block(), &avoid);
    PrLayoutNode inner[2] = {s.box(kept, 40), s.box(kept, 40)};
    s.layout();
    CHECK(s.top(first) == 0);
    CHECK(s.left(kept) == 220);
    CHECK(s.top(kept) == 0);
    CHECK(s.top(inner[1]) == 40);
    CHECK(s.height(s.container) == 80);
}

TEST_CASE("a replaced box is monolithic and goes to the next column whole") {
    Stage s;
    PrLayoutNode first = s.box(s.container, 60);
    PrLayoutBoxStyle box = block(60);
    box.width = prLayoutLengthPx(100);
    PrLayoutNode image = replaced(s.f, s.container, box, natural(100, 60));
    s.layout();
    CHECK(s.top(first) == 0);
    CHECK(s.left(image) == 220);
    CHECK(s.top(image) == 0);
    CHECK(s.height(s.container) == 60);
}

TEST_CASE("lines break between columns") {
    Stage s;
    PrLayoutNode words[6];
    for (PrLayoutNode& w : words)
        w = s.word(s.container, 200);
    s.layout();
    CHECK(s.height(s.container) == 60);
    CHECK(s.top(words[2]) == 40);
    CHECK(s.left(words[3]) == 220);
    CHECK(s.top(words[3]) == 0);
}

TEST_CASE("orphans move a paragraph whose first lines would end a column to the next column") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 60);
    s.box(s.container, 30);
    PrLayoutNode paragraph = s.add(s.container, block());
    PrLayoutNode words[3];
    for (PrLayoutNode& w : words)
        w = s.word(paragraph, 200);
    s.layout();
    // One line fits after the block, which orphans of 2 forbid, so the paragraph starts the second column.
    CHECK(s.left(words[0]) == 220);
    CHECK(s.top(words[0]) == 0);
    CHECK(s.top(words[2]) == 40);
}

TEST_CASE("hyphenate-limit-last keeps the line before a column break from ending in a hyphen") {
    // Ahem at 20px on 20px lines, 10 characters to a column, in English, whose `hyphenation` is hy-phen-ation. Two
    // lines fill a column: `hyphen-` and `ation hy-`, then `phenation` in the next.
    auto inFirst = [](PrLayoutHyphenateLast last) {
        PrLayoutFragmentationStyle columns = Stage::counted(2);
        columns.columnFill = PrLayoutColumnFill_Auto;
        Stage s(columns, 40);
        const PrFontFamily families[] = {s.f.family("Ahem.ttf", "Ahem")};
        PrLayoutFontStyle font = prLayoutFontStyleDefault();
        font.font = textFontOf(20, families, prLocaleFromTag("en-US"));
        font.lineHeight = prLayoutLineHeightPx(20);
        font.hyphens = PrTextHyphens_Auto;
        font.hyphenateLimitLast = last;
        font.orphans = 1;
        font.widows = 1;
        PrLayoutNode paragraph = s.add(s.container, block(), nullptr, nullptr, nullptr, &font);
        s.f.text(paragraph, "hyphenation hyphenation");
        s.layout();
        // The glyphs drawn in the first column, the hyphens and the space included.
        Array<DrawnGlyph> drawn = drawnGlyphs(s.f.tree);
        uint32_t count = 0;
        for (const DrawnGlyph& glyph : drawn)
            count += glyph.x < double(s.f.bounds(s.container).left) + 210 ? 1 : 0;
        return count;
    };
    CHECK(inFirst(PrLayoutHyphenateLast_None) == 16);
    CHECK(inFirst(PrLayoutHyphenateLast_Spread) == 16);
    // The second line ends at the space, and the column holds `hyphen-` and `ation`.
    CHECK(inFirst(PrLayoutHyphenateLast_Column) == 12);
    CHECK(inFirst(PrLayoutHyphenateLast_Always) == 12);
}

TEST_CASE("widows move the last lines of a column to the next column with the lines after the break") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 60);
    PrLayoutNode paragraph = s.add(s.container, block());
    PrLayoutNode words[4];
    for (PrLayoutNode& w : words)
        w = s.word(paragraph, 200);
    s.layout();
    // Three lines fit in the first column, which would leave one after the break, so widows of 2 move the third.
    CHECK(s.left(words[1]) == 0);
    CHECK(s.left(words[2]) == 220);
    CHECK(s.top(words[2]) == 0);
    CHECK(s.top(words[3]) == 20);
}

TEST_CASE("a flex item taller than a column breaks inside, and its content continues in the next column") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 100);
    PrLayoutBoxStyle flexBox = block();
    flexBox.display = PrLayoutDisplay_Flex;
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    PrLayoutNode container = s.add(s.container, flexBox, nullptr, &flex);
    PrLayoutBoxStyle itemBox = block();
    itemBox.width = prLayoutLengthPx(100);
    PrLayoutNode item = s.add(container, itemBox);
    PrLayoutNode boxes[3] = {s.box(item, 40), s.box(item, 40), s.box(item, 40)};
    s.layout();
    // Two boxes fit in the first column, and the third continues the item at the top of the second.
    CHECK(s.left(boxes[1]) == 0);
    CHECK(s.top(boxes[1]) == 40);
    CHECK(s.left(boxes[2]) == 220);
    CHECK(s.top(boxes[2]) == 0);
}

TEST_CASE("a spanner goes across the container between column sets") {
    Stage s;
    PrLayoutFragmentationStyle span = prLayoutFragmentationStyleDefault();
    span.columnSpan = PrLayoutColumnSpan_All;
    PrLayoutNode first = s.box(s.container, 50);
    PrLayoutNode spanner = s.add(s.container, block(30), &span);
    PrLayoutNode after[2] = {s.box(s.container, 50), s.box(s.container, 50)};
    s.layout();
    CHECK(s.top(first) == 0);
    CHECK(s.top(spanner) == 50);
    CHECK(double(s.at(spanner).right) == 420);
    CHECK(s.top(after[0]) == 80);
    CHECK(s.left(after[1]) == 220);
    CHECK(s.top(after[1]) == 80);
    CHECK(s.height(s.container) == 130);
}

TEST_CASE("column-fill auto fills each column in turn in a definite height") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 120);
    PrLayoutNode blocks[4];
    for (PrLayoutNode& b : blocks)
        b = s.box(s.container, 50);
    s.layout();
    CHECK(s.top(blocks[1]) == 50);
    CHECK(s.left(blocks[2]) == 220);
    CHECK(s.top(blocks[3]) == 50);
    CHECK(s.height(s.container) == 120);
}

TEST_CASE("a nested multi-column container that starts past a column's end goes to the next column whole") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 100);
    s.box(s.container, 150);
    PrLayoutNode inner = s.add(s.container, block(), &columns);
    PrLayoutNode content = s.add(inner, block(100));
    s.layout();
    CHECK(prLayoutNodeBoxes(s.f.tree, inner, PrLayoutCoordinates_Viewport, nullptr, 0) == 1);
    CHECK(s.left(inner) == 220);
    CHECK(s.top(inner) == 0);
    CHECK(s.top(content) == 0);
}

TEST_CASE("a nested multi-column container below other content moves what does not fit its columns to the next column") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 100);
    s.box(s.container, 70);
    PrLayoutNode inner = s.add(s.container, block(), &columns);
    PrLayoutNode first = s.box(inner, 20);
    PrLayoutNode second = s.box(inner, 50);
    s.layout();
    CHECK(s.top(first) == 70);
    CHECK(s.left(second) == 220);
    CHECK(s.top(second) == 0);
}

TEST_CASE("a nested multi-column container whose orphans fit in none of its columns goes to the next column whole") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 160);
    s.box(s.container, 100);
    PrLayoutFontStyle font = Stage::font0();
    font.orphans = 2;
    font.widows = 2;
    PrLayoutNode inner = s.add(s.container, block(100), &columns, nullptr, nullptr, &font);
    PrLayoutNode words[2] = {s.word(inner, 90, 50), s.word(inner, 90, 50)};
    s.layout();
    CHECK(prLayoutNodeBoxes(s.f.tree, inner, PrLayoutCoordinates_Viewport, nullptr, 0) == 1);
    CHECK(s.left(inner) == 220);
    CHECK(s.top(inner) == 0);
    CHECK(s.left(words[0]) == 220);
    CHECK(s.top(words[0]) == 0);
    CHECK(s.top(words[1]) == 50);
}

TEST_CASE("a nested multi-column container taller than its content lays the content out in its first piece alone") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 100);
    PrLayoutNode inner = s.add(s.container, block(200), &columns);
    PrLayoutNode content = s.box(inner, 50);
    s.layout();
    CHECK(prLayoutNodeBoxes(s.f.tree, inner, PrLayoutCoordinates_Viewport, nullptr, 0) == 2);
    CHECK(prLayoutNodeBoxes(s.f.tree, content, PrLayoutCoordinates_Viewport, nullptr, 0) == 1);
    CHECK(s.left(content) == 0);
    CHECK(s.top(content) == 0);
    // The second piece holds no content, so the point where a copy of the content would be hits the container.
    PrRect stage = s.f.bounds(s.container);
    CHECK(s.f.hit(PrVec2{stage.left + 225, stage.top + 5}) == inner);
}

TEST_CASE("an unforced column break truncates the block-start margin of a box that establishes a formatting context") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 100);
    s.box(s.container, 100);
    PrLayoutBoxStyle root = block(50);
    root.display = PrLayoutDisplay_FlowRoot;
    setMargins(root, 20, 0);
    PrLayoutNode after = s.add(s.container, root);
    s.layout();
    CHECK(s.left(after) == 220);
    CHECK(s.top(after) == 0);
}

TEST_CASE("columns past the count overflow in the inline direction") {
    Stage s(Stage::counted(2), 100);
    PrLayoutNode blocks[6];
    for (PrLayoutNode& b : blocks)
        b = s.box(s.container, 50);
    s.layout();
    CHECK(s.left(blocks[2]) == 220);
    CHECK(s.left(blocks[4]) == 440);
    CHECK(s.top(blocks[5]) == 50);
    CHECK(s.height(s.container) == 100);
}

TEST_CASE("a column rule paints in the middle of the gap between columns with content") {
    Stage s;
    PrLayoutDecorationStyle decoration = prLayoutDecorationStyleDefault();
    decoration.columnRuleStyle = PrDrawBorderStyle_Solid;
    decoration.columnRuleWidth = prLayoutUnitFromPx(4);
    decoration.columnRuleColor = prColor16FromColor(PrColor{1, 0, 0, 1});
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    flex.columnGap = prLayoutLengthPx(20);
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(420);
    PrLayoutNode ruled = s.add(s.root, box, &columns, &flex, &decoration);
    for (int i = 0; i < 2; ++i)
        s.box(ruled, 50);
    s.layout();
    PrRect at = s.f.bounds(ruled);
    Array<uint8_t> pixels = render(s.f.tree, 800, 200);
    uint32_t y = uint32_t(at.top) + 25;
    CHECK(pixel(pixels, 800, 210, y) == "255 0 0 255");
    CHECK(pixel(pixels, 800, 205, y) == "0 0 0 0");
    CHECK(pixel(pixels, 800, 210, uint32_t(at.top) + 55) == "0 0 0 0");
}

TEST_CASE("a change in one column lays out the container again from its cached boxes") {
    Stage s;
    PrLayoutNode blocks[4];
    for (PrLayoutNode& b : blocks)
        b = s.box(s.container, 50);
    s.layout();
    PrLayoutStyle record = prLayoutStyleRecord(s.f.tree, prLayoutNodeStyle(s.f.tree, blocks[3]));
    PrLayoutBoxStyle box = block(70);
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(s.f.tree, &box);
    prLayoutNodeSetStyle(s.f.tree, blocks[3], prLayoutStyleIntern(s.f.tree, &record));
    s.layout();
    CHECK(s.height(s.container) == 120);
    CHECK(s.left(blocks[3]) == 220);
    CHECK(s.top(blocks[3]) == 50);
}

TEST_CASE("a change inside a box laid out after an unforced break lays its ancestors out again") {
    // The box after the break is laid out without its truncated margin, which keeps no result: its marks still go.
    Stage s = Stage::filled();
    s.box(s.container, 100);
    PrLayoutBoxStyle margined = block();
    margined.margin[PrRectSide_Top] = prLayoutLengthPx(20);
    PrLayoutNode after = s.add(s.container, margined);
    PrLayoutNode inner = s.add(after, block(30));
    PrLayoutNode last = s.box(s.container, 10);
    s.layout();
    CHECK(s.left(last) == 140);
    CHECK(s.top(last) == 30);
    PrLayoutStyle record = prLayoutStyleRecord(s.f.tree, prLayoutNodeStyle(s.f.tree, inner));
    PrLayoutBoxStyle taller = block(50);
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(s.f.tree, &taller);
    prLayoutNodeSetStyle(s.f.tree, inner, prLayoutStyleIntern(s.f.tree, &record));
    s.layout();
    CHECK(s.top(last) == 50);
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(s.f.tree, &margined);
    PrLayoutBoxStyle shorter = block(40);
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(s.f.tree, &shorter);
    prLayoutNodeSetStyle(s.f.tree, inner, prLayoutStyleIntern(s.f.tree, &record));
    s.layout();
    CHECK(s.top(last) == 40);
}

TEST_CASE("a block of a fixed height breaks where a column ends") {
    Stage s;
    PrLayoutNode tall = s.add(s.container, block(100));
    s.layout();
    CHECK(s.height(s.container) == 50);
    CHECK(s.height(tall) == 50);
}

TEST_CASE("content that overflows a block of a fixed height goes on in the next column beside what follows the block") {
    // Columns 100px tall that fill in order. The block ends at its 70px in the first column, and the box after it
    // follows it there. The child that overflows the block breaks where the column ends, and goes on at the top of the
    // second column, as does the content that the box after the block takes past the end.
    Stage s = Stage::filled();
    PrLayoutNode fixed = s.add(s.container, block(70));
    PrLayoutNode overflowing = s.add(fixed, block(150));
    PrLayoutNode after = s.add(s.container, block(60));
    s.layout();
    PrRect pieces[3];
    REQUIRE(s.pieces(fixed, pieces, 3) == 2);
    checkPiece(pieces[0], 0, 0, 70);
    checkPiece(pieces[1], 140, 0, 0);
    REQUIRE(s.pieces(overflowing, pieces, 3) == 2);
    checkPiece(pieces[0], 0, 0, 100);
    checkPiece(pieces[1], 140, 0, 50);
    REQUIRE(s.pieces(after, pieces, 3) == 2);
    checkPiece(pieces[0], 0, 70, 30);
    checkPiece(pieces[1], 140, 0, 30);
}

TEST_CASE("content that overflows a block of a maximum height goes on in the next column, through its ancestors") {
    // The block in a wrapper reaches its maximum of 40px, and the child that overflows it goes on in the second column.
    // The wrapper ends with it in the first, and its own content goes on only in the child.
    Stage s = Stage::filled();
    PrLayoutNode wrapper = s.add(s.container, block());
    PrLayoutBoxStyle box = block();
    box.maxHeight = prLayoutLengthPx(40);
    PrLayoutNode limited = s.add(wrapper, box);
    PrLayoutNode overflowing = s.add(limited, block(130));
    PrLayoutNode after = s.add(wrapper, block(20));
    s.layout();
    PrRect pieces[3];
    REQUIRE(s.pieces(overflowing, pieces, 3) == 2);
    checkPiece(pieces[0], 0, 0, 100);
    checkPiece(pieces[1], 140, 0, 30);
    REQUIRE(s.pieces(limited, pieces, 3) == 2);
    checkPiece(pieces[0], 0, 0, 40);
    CHECK(s.top(after) == 40);
    CHECK(s.left(after) == 0);
    REQUIRE(s.pieces(wrapper, pieces, 3) == 2);
    checkPiece(pieces[0], 0, 0, 60);
    checkPiece(pieces[1], 140, 0, 0);
}

TEST_CASE("content that overflows a block of a fixed height that clips it takes no room past the block") {
    // The 150px block clips its 400px child. It breaks at the first column's end and ends 50px into the second, and
    // nothing of the child is seen past that, so no column holds more of it.
    Stage s = Stage::filled();
    PrLayoutBoxStyle clipping = block(150);
    clipping.overflowY = PrLayoutOverflow_Clip;
    PrLayoutNode fixed = s.add(s.container, clipping);
    PrLayoutNode clipped = s.add(fixed, block(400));
    PrLayoutNode after = s.add(s.container, block(20));
    s.layout();
    PrRect pieces[4];
    REQUIRE(s.pieces(fixed, pieces, 4) == 2);
    checkPiece(pieces[1], 140, 0, 50);
    CHECK(s.pieces(clipped, pieces, 4) == 2);
    REQUIRE(s.pieces(after, pieces, 4) == 1);
    checkPiece(pieces[0], 140, 50, 20);
}

TEST_CASE("a block that holds nothing in a column before its content overflows goes to the next column whole") {
    // The 15px block fits in the 20px left of the column, but its first content is a replaced box taller than that. The
    // block places nothing there, so it goes to the next column whole rather than ending empty in the first.
    Stage s = Stage::filled();
    s.box(s.container, 80);
    PrLayoutNode fixed = s.add(s.container, block(15));
    PrLayoutBoxStyle box = block(60);
    box.width = prLayoutLengthPx(100);
    PrLayoutNode image = replaced(s.f, fixed, box, natural(100, 60));
    s.layout();
    PrRect pieces[3];
    REQUIRE(s.pieces(fixed, pieces, 3) == 1);
    checkPiece(pieces[0], 140, 0, 15);
    CHECK(s.left(image) == 140);
    CHECK(s.top(image) == 0);
}

TEST_CASE("the scrolling area of a box that breaks covers its pieces stitched together, with what overflows them") {
    // Balanced columns of 100px: the 300px child overflows the 100px box, and both have a piece in each column.
    Stage s(Stage::counted(3), 400, 0);
    PrLayoutNode box = s.add(s.container, block(100));
    PrLayoutNode overflowing = s.add(box, block(300));
    s.layout();
    PrRect pieces[3];
    REQUIRE(s.pieces(overflowing, pieces, 3) == 3);
    const PrLayoutNode nodes[] = {box, overflowing};
    for (PrLayoutNode node : nodes) {
        PrLayoutScrollInfo info{};
        REQUIRE(prLayoutNodeScrollInfo(s.f.tree, node, &info));
        CHECK(prRectHeight(prLayoutRectToPx(info.content)) == 300);
    }
}

TEST_CASE("box-decoration-break clone gives each piece its border, which takes room in each column") {
    const PrLayoutBoxDecorationBreak decorations[] = {
        PrLayoutBoxDecorationBreak_Slice,
        PrLayoutBoxDecorationBreak_Clone,
    };
    for (PrLayoutBoxDecorationBreak decoration : decorations) {
        Stage s;
        PrLayoutFragmentationStyle fragmentation = prLayoutFragmentationStyleDefault();
        fragmentation.boxDecorationBreak = decoration;
        PrLayoutBoxStyle box = block();
        box.border[PrRectSide_Top] = prLayoutUnitFromPx(10);
        box.border[PrRectSide_Bottom] = prLayoutUnitFromPx(10);
        PrLayoutNode parent = s.add(s.container, box, &fragmentation);
        PrLayoutNode children[4];
        for (PrLayoutNode& c : children)
            c = s.box(parent, 50);
        s.layout();
        bool clones = decoration == PrLayoutBoxDecorationBreak_Clone;
        CHECK(s.height(s.container) == (clones ? 120 : 110));
        CHECK(s.top(children[0]) == 10);
        CHECK(s.left(children[2]) == 220);
        CHECK(s.top(children[2]) == (clones ? 10 : 0));
    }
}

TEST_CASE("a box that breaks casts its shadow from the unbroken box, and none at a side where it breaks") {
    // A green box 100px wide and 250px tall, with a red shadow that spreads 10px, in three columns 140px wide and 100px
    // tall: its pieces are 100px, 100px and 50px tall.
    Stage s = Stage::filled();
    PrLayoutDecorationStyle decoration = prLayoutDecorationStyleDefault();
    decoration.background = prColor16FromColor(PrColor{0, 1, 0, 1});
    PrLayoutShadow shadow{.spread = 10, .color = prColor16FromColor(PrColor{1, 0, 0, 1})};
    decoration.shadows = prLayoutShadowIntern(s.f.tree, &shadow, 1);
    PrLayoutBoxStyle box = block(250);
    box.width = prLayoutLengthPx(100);
    s.add(s.container, box, nullptr, nullptr, &decoration);
    s.layout();
    PrRect stage = s.f.bounds(s.container);
    Array<uint8_t> pixels = render(s.f.tree, 800, 300);
    auto at = [&](float x, float y) { return pixel(pixels, 800, uint32_t(stage.left + x), uint32_t(stage.top + y)); };
    // Beside each piece the shadow shows, and below the last.
    CHECK(at(105, 50) == "255 0 0 255");
    CHECK(at(245, 50) == "255 0 0 255");
    CHECK(at(330, 55) == "255 0 0 255");
    // Below the first and second pieces, where the box breaks, it does not.
    CHECK(at(50, 105) == "0 0 0 0");
    CHECK(at(190, 105) == "0 0 0 0");
}

TEST_CASE("a box that breaks rounds the corners of the unbroken box, which may curve into an earlier piece") {
    // A green box 100px wide and 120px tall with corners of 50px, in columns 100px tall: its pieces are 100px and 20px
    // tall, and its block-end corners curve from 70px down, in the first piece.
    Stage s = Stage::filled();
    PrLayoutDecorationStyle decoration = prLayoutDecorationStyleDefault();
    decoration.background = prColor16FromColor(PrColor{0, 1, 0, 1});
    for (PrLayoutLength& radius : decoration.radii)
        radius = prLayoutLengthPx(50);
    PrLayoutBoxStyle box = block(120);
    box.width = prLayoutLengthPx(100);
    PrLayoutNode rounded = s.add(s.container, box, nullptr, nullptr, &decoration);
    s.layout();
    PrRect stage = s.f.bounds(s.container);
    Array<uint8_t> pixels = render(s.f.tree, 800, 300);
    auto at = [&](float x, float y) { return pixel(pixels, 800, uint32_t(stage.left + x), uint32_t(stage.top + y)); };
    CHECK(at(50, 99) == "0 255 0 255");
    CHECK(at(1, 99) == "0 0 0 0");
    CHECK(at(98, 99) == "0 0 0 0");
    // The second piece holds the rest of those corners.
    CHECK(at(190, 1) == "0 255 0 255");
    CHECK(at(141, 1) == "0 0 0 0");
    // The box is hit where it paints.
    CHECK(s.f.hit(PrVec2{stage.left + 50, stage.top + 99}) == rounded);
    CHECK(s.f.hit(PrVec2{stage.left + 1, stage.top + 99}) != rounded);
}

TEST_CASE("a box that breaks paints a background whose layers blend, one of them fixed, in each of its pieces") {
    // Layers that blend are one group, in which a fixed layer is not pinned to the viewport.
    Stage s = Stage::filled();
    const PrLayoutColorStop stops[] = {
        PrLayoutColorStop{.position = prLayoutLengthAuto(), .color = prColor16FromColor(PrColor{0, 1, 0, 1})},
        PrLayoutColorStop{.position = prLayoutLengthAuto(), .color = prColor16FromColor(PrColor{0, 1, 0, 1})},
    };
    PrLayoutBackgroundLayer layers[2] = {prLayoutBackgroundLayerDefault(), prLayoutBackgroundLayerDefault()};
    for (PrLayoutBackgroundLayer& layer : layers) {
        layer.kind = PrLayoutImageKind_Gradient;
        layer.gradient = prLayoutGradientDefault();
        layer.gradient.space = PrColorSpace_Srgb;
        layer.gradient.stops = stops;
        layer.gradient.stopCount = 2;
    }
    layers[0].attachment = PrLayoutBackgroundAttachment_Fixed;
    layers[0].blendMode = PrDrawBlendMode_Multiply;
    PrLayoutDecorationStyle decoration = prLayoutDecorationStyleDefault();
    decoration.backgroundLayers = prLayoutBackgroundIntern(s.f.tree, layers, 2);
    PrLayoutBoxStyle box = block(250);
    box.width = prLayoutLengthPx(100);
    s.add(s.container, box, nullptr, nullptr, &decoration);
    s.layout();
    PrRect stage = s.f.bounds(s.container);
    Array<uint8_t> pixels = render(s.f.tree, 800, 300);
    auto at = [&](float x, float y) { return pixel(pixels, 800, uint32_t(stage.left + x), uint32_t(stage.top + y)); };
    CHECK(at(50, 50) == "0 255 0 255");
    CHECK(at(190, 50) == "0 255 0 255");
    CHECK(at(330, 25) == "0 255 0 255");
    CHECK(at(330, 75) == "0 0 0 0");
}

TEST_CASE("a block of a fixed height keeps the size of the whole box through the edges that its pieces leave out") {
    // A box 80px tall with 20px of padding at its block start, in columns 50px tall that fill in order. Under slice,
    // only its first piece has the padding; under clone, each has it. The pieces' content boxes share a height of the
    // content box, and their border boxes one of the border box.
    struct Case {
        PrLayoutBoxSizing sizing;
        PrLayoutBoxDecorationBreak decoration;
        double heights[3];
    };
    const Case cases[] = {
        {PrLayoutBoxSizing_ContentBox, PrLayoutBoxDecorationBreak_Slice, {50, 50, 0}},
        {PrLayoutBoxSizing_BorderBox, PrLayoutBoxDecorationBreak_Slice, {50, 30, 0}},
        {PrLayoutBoxSizing_ContentBox, PrLayoutBoxDecorationBreak_Clone, {50, 50, 40}},
        {PrLayoutBoxSizing_BorderBox, PrLayoutBoxDecorationBreak_Clone, {50, 30, 0}},
    };
    PrLayoutFragmentationStyle columns = Stage::counted(3);
    columns.columnFill = PrLayoutColumnFill_Auto;
    for (const Case& c : cases) {
        Stage s(columns, 50);
        PrLayoutFragmentationStyle fragmentation = prLayoutFragmentationStyleDefault();
        fragmentation.boxDecorationBreak = c.decoration;
        PrLayoutBoxStyle box = block(80);
        box.boxSizing = c.sizing;
        box.padding[PrRectSide_Top] = prLayoutLengthPx(20);
        PrLayoutNode tall = s.add(s.container, box, &fragmentation);
        s.layout();
        PrLayoutRect boxes[4];
        uint32_t count = prLayoutNodeBoxes(s.f.tree, tall, PrLayoutCoordinates_Viewport, boxes, 4);
        CAPTURE(int(c.sizing));
        CAPTURE(int(c.decoration));
        REQUIRE(count == (c.heights[2] > 0 ? 3u : 2u));
        for (uint32_t i = 0; i < count; ++i)
            CHECK(prRectHeight(prLayoutRectToPx(boxes[i])) == c.heights[i]);
    }
}

TEST_CASE("a border-box minimum height counts the padding that a block's later pieces leave out") {
    // A box at least 80px tall, border box, with 20px of padding at its block start: 50px in the first column and the
    // 30px left in the second.
    PrLayoutFragmentationStyle columns = Stage::counted(3);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 50);
    PrLayoutBoxStyle box = block();
    box.boxSizing = PrLayoutBoxSizing_BorderBox;
    box.minHeight = prLayoutLengthPx(80);
    box.padding[PrRectSide_Top] = prLayoutLengthPx(20);
    PrLayoutNode tall = s.add(s.container, box);
    s.layout();
    PrLayoutRect boxes[4];
    REQUIRE(prLayoutNodeBoxes(s.f.tree, tall, PrLayoutCoordinates_Viewport, boxes, 4) == 2);
    CHECK(prRectHeight(prLayoutRectToPx(boxes[0])) == 50);
    CHECK(prRectHeight(prLayoutRectToPx(boxes[1])) == 30);
}

TEST_CASE("a multi-column container of a fixed height fills only what its earlier pieces left of it") {
    // A container 80px tall whose content is taller, in columns 50px tall: its second piece is the 30px left of it, and
    // the content that its columns there do not fit overflows in columns past them.
    PrLayoutFragmentationStyle columns = Stage::counted(3);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 50);
    PrLayoutFragmentationStyle inner = Stage::counted(2);
    inner.columnFill = PrLayoutColumnFill_Auto;
    PrLayoutNode multicol = s.add(s.container, block(80), &inner);
    PrLayoutNode content = s.add(multicol, block(400));
    s.layout();
    PrLayoutRect boxes[4];
    REQUIRE(prLayoutNodeBoxes(s.f.tree, multicol, PrLayoutCoordinates_Viewport, boxes, 4) == 2);
    CHECK(prRectHeight(prLayoutRectToPx(boxes[0])) == 50);
    CHECK(prRectHeight(prLayoutRectToPx(boxes[1])) == 30);
    PrLayoutRect pieces[16];
    REQUIRE(prLayoutNodeBoxes(s.f.tree, content, PrLayoutCoordinates_Viewport, pieces, 16) == 12);
    for (uint32_t i = 2; i < 12; ++i)
        CHECK(prRectHeight(prLayoutRectToPx(pieces[i])) == 30);
}

TEST_CASE("a positioned inline box that starts in a later column, with a box out of flow in it, lays out and paints") {
    Stage s;
    for (int i = 0; i < 3; ++i)
        s.word(s.container, 200);
    PrLayoutBoxStyle relative = inlineBox();
    relative.position = PrLayoutPosition_Relative;
    PrLayoutNode span = s.add(s.container, relative);
    PrLayoutNode word = s.word(span, 200);
    PrLayoutBoxStyle absolute = block(10);
    absolute.width = prLayoutLengthPx(10);
    absolute.position = PrLayoutPosition_Absolute;
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    s.add(word, absolute, nullptr, nullptr, &red);
    s.layout();
    CHECK(s.height(s.container) == 40);
    // The lines of the container's own inline content are placed through its columns. The span's part has the font's
    // content area, which is empty at size 0, on the baseline of the second line of the second column.
    CHECK(s.left(span) == 220);
    CHECK(double(s.at(span).bottom) == 40);
    Array<uint8_t> pixels = render(s.f.tree, 800, 100);
    CHECK(pixels.count() == 800u * 100 * 4);
}

TEST_CASE("a positioned inline box paints and hits its float in a later piece of its block container") {
    // A paragraph of three lines 20px tall in columns 40px tall: its second piece holds the third line, and the float
    // beside it, 20px square at the top of the second column, which does not fit beside the second line.
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 40);
    PrLayoutFontStyle font = Stage::font0();
    font.orphans = 1;
    font.widows = 1;
    PrLayoutNode paragraph = s.add(s.container, block(), nullptr, nullptr, nullptr, &font);
    PrLayoutBoxStyle relative = inlineBox();
    relative.position = PrLayoutPosition_Relative;
    PrLayoutNode span = s.add(paragraph, relative);
    s.word(span, 190);
    s.word(span, 190);
    PrLayoutBoxStyle floated = block(20);
    floated.width = prLayoutLengthPx(20);
    floated.floating = PrLayoutFloat_Left;
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutNode floatBox = s.add(span, floated, nullptr, nullptr, &green);
    s.word(span, 150);
    s.layout();
    CHECK(s.left(floatBox) == 220);
    CHECK(s.top(floatBox) == 0);
    PrRect at = s.f.bounds(s.container);
    Array<uint8_t> pixels = render(s.f.tree, 800, 100);
    CHECK(pixel(pixels, 800, uint32_t(at.left) + 225, uint32_t(at.top) + 5) == "0 255 0 255");
    CHECK(s.f.hit(PrVec2{at.left + 225, at.top + 5}) == floatBox);
}

TEST_CASE("a multi-column container's first baseline is its first column's, which a flex line aligns by") {
    Stage s;
    PrLayoutBoxStyle flexBox = block();
    flexBox.display = PrLayoutDisplay_Flex;
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    flex.alignItems = PrLayoutAlignment_Baseline;
    PrLayoutNode line = s.add(s.root, flexBox, nullptr, &flex);
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(420);
    PrLayoutNode multicol = s.add(line, box, &columns);
    s.word(multicol, 200);
    s.word(multicol, 200);
    PrLayoutNode tall = s.add(line, block());
    s.word(tall, 100, 40);
    s.layout();
    // The words are lines of 20px, one in each column, whose baselines are their bottom edges.
    CHECK(double(s.f.bounds(multicol).top - s.f.bounds(tall).top) == 20);
}

TEST_CASE("a float that does not fit and avoids breaks goes to the next column, and the lines beside it move with it") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 100);
    s.box(s.container, 60);
    PrLayoutBoxStyle box = block(60);
    box.floating = PrLayoutFloat_Left;
    box.width = prLayoutLengthPx(100);
    PrLayoutFragmentationStyle avoid = prLayoutFragmentationStyleDefault();
    avoid.breakInside = PrLayoutBreakInside_Avoid;
    PrLayoutNode floated = s.add(s.container, box, &avoid);
    PrLayoutNode word = s.word(s.container, 100);
    s.layout();
    CHECK(s.left(floated) == 220);
    CHECK(s.top(floated) == 0);
    CHECK(s.left(word) == 320);
    CHECK(s.top(word) == 0);
}

TEST_CASE("a flex container breaks between its lines, which continue at the top of the next column") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 100);
    PrLayoutBoxStyle flexBox = block();
    flexBox.display = PrLayoutDisplay_Flex;
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    flex.wrap = PrLayoutFlexWrap_Wrap;
    PrLayoutNode container = s.add(s.container, flexBox, nullptr, &flex);
    PrLayoutNode items[3];
    for (PrLayoutNode& item : items) {
        PrLayoutBoxStyle box = block(40);
        box.width = prLayoutLengthPx(200);
        item = s.add(container, box);
    }
    s.layout();
    CHECK(s.top(items[1]) == 40);
    CHECK(s.left(items[2]) == 220);
    CHECK(s.top(items[2]) == 0);
}

TEST_CASE("a positioned box that breaks across columns paints each of its pieces") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 100);
    PrLayoutBoxStyle relative = block();
    relative.position = PrLayoutPosition_Relative;
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutNode positioned = s.add(s.container, relative, nullptr, nullptr, &green);
    s.box(positioned, 60);
    s.box(positioned, 60);
    s.layout();
    PrRect at = s.f.bounds(s.container);
    Array<uint8_t> pixels = render(s.f.tree, 800, 200);
    // The first piece fills the first column, and the second holds the second box at the top of the second column, to
    // the right of its replaced content.
    CHECK(pixel(pixels, 800, 150, uint32_t(at.top) + 50) == "0 255 0 255");
    CHECK(pixel(pixels, 800, 370, uint32_t(at.top) + 30) == "0 255 0 255");
    CHECK(pixel(pixels, 800, 370, uint32_t(at.top) + 80) == "0 0 0 0");
}

TEST_CASE("a change in a later piece of a positioned box paints again") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 100);
    PrLayoutBoxStyle relative = block();
    relative.position = PrLayoutPosition_Relative;
    PrLayoutNode positioned = s.add(s.container, relative);
    s.box(positioned, 100);
    PrLayoutDecorationStyle blue = background(PrColor{0, 0, 1, 1});
    PrLayoutNode later = s.add(positioned, block(50), nullptr, nullptr, &blue);
    s.layout();
    PrRect at = s.f.bounds(s.container);
    CHECK(pixel(render(s.f.tree, 800, 200), 800, 300, uint32_t(at.top) + 25) == "0 0 255 255");
    // Only the piece in the second column changes.
    PrLayoutStyle record = prLayoutStyleDefault();
    PrLayoutBoxStyle box = block(50);
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(s.f.tree, &box);
    PrLayoutFontStyle font = Stage::font0();
    record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(s.f.tree, &font);
    PrLayoutDecorationStyle red = background(PrColor{1, 0, 0, 1});
    record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(s.f.tree, &red);
    prLayoutNodeSetStyle(s.f.tree, later, prLayoutStyleIntern(s.f.tree, &record));
    s.layout();
    CHECK(pixel(render(s.f.tree, 800, 200), 800, 300, uint32_t(at.top) + 25) == "255 0 0 255");
}

TEST_CASE("a float that a column ends inside breaks, and continues at the top of the next column before what clears it") {
    // Among inline content, and among blocks in flow.
    const bool blockModes[] = {false, true};
    for (bool blocks : blockModes) {
        CAPTURE(blocks);
        PrLayoutFragmentationStyle columns = Stage::counted(2);
        columns.columnFill = PrLayoutColumnFill_Auto;
        Stage s(columns, 100);
        PrLayoutBoxStyle floatBox = block(160);
        floatBox.floating = PrLayoutFloat_Left;
        floatBox.width = prLayoutLengthPx(100);
        PrLayoutNode floated = s.add(s.container, floatBox);
        PrLayoutNode first = s.box(floated, 80);
        PrLayoutNode second = s.box(floated, 80);
        if (!blocks)
            s.f.text(s.container, " ");
        PrLayoutBoxStyle clearing = block(20);
        clearing.floating = PrLayoutFloat_Left;
        clearing.clear = PrLayoutClear_Left;
        clearing.width = prLayoutLengthPx(100);
        PrLayoutNode cleared = s.add(s.container, clearing);
        if (blocks)
            s.box(s.container, 0);
        s.layout();
        CHECK(s.top(first) == 0);
        CHECK(s.left(second) == 220);
        CHECK(s.top(second) == 0);
        CHECK(s.left(cleared) == 220);
        CHECK(s.top(cleared) == 60);
    }
}

TEST_CASE("a box in a later piece of a box that clips is placed in that piece, and clipped to it") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 100);
    PrLayoutBoxStyle clipping = block();
    clipping.width = prLayoutLengthPx(160);
    clipping.overflowX = clipping.overflowY = PrLayoutOverflow_Clip;
    PrLayoutNode clip = s.add(s.container, clipping);
    s.box(clip, 100);
    // A stacked box paints from its stacking context's list, which the walk reaches in its own containers.
    PrLayoutBoxStyle stacked = block(50);
    stacked.width = prLayoutLengthPx(100);
    stacked.position = PrLayoutPosition_Relative;
    stacked.inset[PrRectSide_Left] = prLayoutLengthPx(80);
    stacked.zIndexed = 1;
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutNode later = s.add(clip, stacked, nullptr, nullptr, &green);
    s.layout();
    // The second piece of the clipping box is at the top of the second column, from 220 to 380.
    CHECK(s.left(later) == 300);
    CHECK(s.top(later) == 0);
    PrRect at = s.f.bounds(s.container);
    Array<uint8_t> pixels = render(s.f.tree, 800, 200);
    CHECK(pixel(pixels, 800, uint32_t(at.left) + 350, uint32_t(at.top) + 25) == "0 255 0 255");
    CHECK(pixel(pixels, 800, uint32_t(at.left) + 390, uint32_t(at.top) + 25) == "0 0 0 0");
    CHECK(s.f.hit(PrVec2{at.left + 350, at.top + 25}) == later);
    CHECK(s.f.hit(PrVec2{at.left + 390, at.top + 25}) != later);
}

TEST_CASE("a box in a later piece of a box that clips paints in that piece, as do the pieces of boxes inside it") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 100);
    PrLayoutBoxStyle clipping = block();
    clipping.width = prLayoutLengthPx(160);
    clipping.overflowX = clipping.overflowY = PrLayoutOverflow_Clip;
    PrLayoutNode clip = s.add(s.container, clipping);
    // A positioned box that the break crosses paints whole, each piece in the piece of the clipping box that holds it.
    PrLayoutBoxStyle relative = block();
    relative.width = prLayoutLengthPx(200);
    relative.position = PrLayoutPosition_Relative;
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutNode positioned = s.add(clip, relative, nullptr, nullptr, &green);
    s.box(positioned, 60);
    s.box(positioned, 60);
    s.layout();
    PrRect at = s.f.bounds(s.container);
    Array<uint8_t> pixels = render(s.f.tree, 800, 200);
    CHECK(pixel(pixels, 800, uint32_t(at.left) + 150, uint32_t(at.top) + 50) == "0 255 0 255");
    CHECK(pixel(pixels, 800, uint32_t(at.left) + 170, uint32_t(at.top) + 50) == "0 0 0 0");
    CHECK(pixel(pixels, 800, uint32_t(at.left) + 370, uint32_t(at.top) + 10) == "0 255 0 255");
    CHECK(pixel(pixels, 800, uint32_t(at.left) + 390, uint32_t(at.top) + 10) == "0 0 0 0");
}

TEST_CASE("a sticky box in a box that clips paints and is hit in each piece of the box that clips") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 100);
    PrLayoutBoxStyle clipping = block();
    clipping.width = prLayoutLengthPx(160);
    clipping.overflowX = clipping.overflowY = PrLayoutOverflow_Clip;
    PrLayoutNode clip = s.add(s.container, clipping);
    // The sticky box has no scroll container to stick in, so it stays where it was laid out, and the break crosses it.
    PrLayoutBoxStyle sticky = block();
    sticky.width = prLayoutLengthPx(200);
    sticky.position = PrLayoutPosition_Sticky;
    sticky.inset[PrRectSide_Top] = prLayoutLengthPx(0);
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutNode stuck = s.add(clip, sticky, nullptr, nullptr, &green);
    s.box(stuck, 60);
    // The second piece of a positioned box in the sticky box paints in the sticky box's second piece.
    PrLayoutBoxStyle relative = block(60);
    relative.position = PrLayoutPosition_Relative;
    PrLayoutDecorationStyle blue = background(PrColor{0, 0, 1, 1});
    PrLayoutNode inside = s.add(stuck, relative, nullptr, nullptr, &blue);
    s.layout();
    PrRect at = s.f.bounds(s.container);
    Array<uint8_t> pixels = render(s.f.tree, 800, 200);
    CHECK(pixel(pixels, 800, uint32_t(at.left) + 150, uint32_t(at.top) + 50) == "0 255 0 255");
    CHECK(pixel(pixels, 800, uint32_t(at.left) + 170, uint32_t(at.top) + 50) == "0 0 0 0");
    CHECK(pixel(pixels, 800, uint32_t(at.left) + 370, uint32_t(at.top) + 10) == "0 0 255 255");
    CHECK(pixel(pixels, 800, uint32_t(at.left) + 390, uint32_t(at.top) + 10) == "0 0 0 0");
    CHECK(s.f.hit(PrVec2{at.left + 150, at.top + 50}) == stuck);
    CHECK(s.f.hit(PrVec2{at.left + 370, at.top + 10}) == inside);
    CHECK(s.f.hit(PrVec2{at.left + 390, at.top + 10}) != inside);
}

TEST_CASE("a box that clips clips each piece to its own padding box, which has no border where a break slices it") {
    const PrLayoutBoxDecorationBreak decorations[] = {
        PrLayoutBoxDecorationBreak_Slice,
        PrLayoutBoxDecorationBreak_Clone,
    };
    for (PrLayoutBoxDecorationBreak decoration : decorations) {
        PrLayoutFragmentationStyle columns = Stage::counted(2);
        columns.columnFill = PrLayoutColumnFill_Auto;
        Stage s(columns, 100);
        PrLayoutFragmentationStyle fragmentation = prLayoutFragmentationStyleDefault();
        fragmentation.boxDecorationBreak = decoration;
        PrLayoutBoxStyle clipping = block();
        clipping.width = prLayoutLengthPx(160);
        clipping.border[PrRectSide_Top] = prLayoutUnitFromPx(10);
        clipping.border[PrRectSide_Bottom] = prLayoutUnitFromPx(10);
        clipping.overflowX = clipping.overflowY = PrLayoutOverflow_Clip;
        PrLayoutNode clip = s.add(s.container, clipping, &fragmentation);
        PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
        s.add(clip, block(160), nullptr, nullptr, &green);
        s.layout();
        PrRect at = s.f.bounds(s.container);
        Array<uint8_t> pixels = render(s.f.tree, 800, 200);
        bool clones = decoration == PrLayoutBoxDecorationBreak_Clone;
        const char* inside = clones ? "0 0 0 0" : "0 255 0 255";
        // The end of the first piece, and the start of the second.
        CHECK(pixel(pixels, 800, uint32_t(at.left) + 50, uint32_t(at.top) + 95) == inside);
        CHECK(pixel(pixels, 800, uint32_t(at.left) + 270, uint32_t(at.top) + 5) == inside);
        CHECK(pixel(pixels, 800, uint32_t(at.left) + 50, uint32_t(at.top) + 50) == "0 255 0 255");
    }
}

TEST_CASE("a text whose lines a column break crosses has a box on each line, in each piece of its block container") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 20);
    const PrFontFamily families[] = {s.f.family("Ahem.ttf", "Ahem")};
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    font.font = textFontOf(10, families);
    font.lineHeight = prLayoutLineHeightPx(10);
    PrLayoutNode parent = s.add(s.container, block(), nullptr, nullptr, nullptr, &font);
    // Each word fills a line of the 200px column, and each column holds two lines.
    PrLayoutNode text = s.f.text(parent, "aaaaaaaaaaaaaaaaaaaa bbbbbbbbbbbbbbbbbbbb cccccccccccccccccccc dddddddddddddddddddd");
    s.layout();
    PrLayoutRect boxes[5];
    REQUIRE(prLayoutNodeBoxes(s.f.tree, text, PrLayoutCoordinates_Viewport, boxes, 5) == 4);
    PrRect stage = s.f.bounds(s.container);
    PrRect third = prLayoutRectToPx(boxes[2]);
    CHECK(double(third.left - stage.left) == 220);
    CHECK(double(third.top - stage.top) == 0);
    CHECK(double(prLayoutRectToPx(boxes[1]).top - stage.top) == 10);
}

TEST_CASE("a text in a multi-column container has a box on each line, in every column, after a block or not") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    const bool modes[] = {false, true};
    for (bool afterBlock : modes) {
        CAPTURE(afterBlock);
        Stage s(columns, 20);
        const PrFontFamily families[] = {s.f.family("Ahem.ttf", "Ahem")};
        PrLayoutFontStyle font = prLayoutFontStyleDefault();
        font.font = textFontOf(10, families);
        font.lineHeight = prLayoutLineHeightPx(10);
        font.orphans = 1;
        font.widows = 1;
        PrLayoutNode parent = s.add(s.container, block(), nullptr, nullptr, nullptr, &font);
        // The lines are in the columns, or in an anonymous block in each column after the block.
        if (afterBlock)
            s.add(parent, block(10));
        PrLayoutNode text = s.f.text(parent, "aaaaaaaaaaaaaaaaaaaa bbbbbbbbbbbbbbbbbbbb cccccccccccccccccccc");
        if (afterBlock)
            s.add(parent, block(10));
        s.layout();
        PrLayoutRect boxes[4];
        REQUIRE(prLayoutNodeBoxes(s.f.tree, text, PrLayoutCoordinates_Viewport, boxes, 4) == 3);
        PrRect stage = s.f.bounds(s.container);
        PrRect last = prLayoutRectToPx(boxes[2]);
        CHECK(double(last.left - stage.left) == 220);
        CHECK(double(last.top - stage.top) == (afterBlock ? 10 : 0));
    }
}

TEST_CASE("a box that a break split keeps no pieces once it is an inline box") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 20);
    const PrFontFamily families[] = {s.f.family("Ahem.ttf", "Ahem")};
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    font.font = textFontOf(10, families);
    font.lineHeight = prLayoutLineHeightPx(10);
    PrLayoutNode split = s.add(s.container, block(), nullptr, nullptr, nullptr, &font);
    // Each word fills a line of the 200px column, and each column holds two lines.
    s.f.text(split, "aaaaaaaaaaaaaaaaaaaa bbbbbbbbbbbbbbbbbbbb cccccccccccccccccccc dddddddddddddddddddd");
    s.layout();
    PrLayoutRect boxes[3];
    CHECK(prLayoutNodeBoxes(s.f.tree, split, PrLayoutCoordinates_Viewport, boxes, 3) == 2);
    PrLayoutStyle record = prLayoutStyleDefault();
    PrLayoutBoxStyle box = inlineBox();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(s.f.tree, &box);
    record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(s.f.tree, &font);
    prLayoutNodeSetStyle(s.f.tree, split, prLayoutStyleIntern(s.f.tree, &record));
    s.layout();
    CHECK(verified(s.f.tree));
}

TEST_CASE("a stacking context that a break split paints and hits each box of its list in the piece that holds it") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 100);
    // Each piece scales about its own center: the second, 100 by 50 at the top of the second column, about (270, 25).
    PrLayoutStyle record = prLayoutStyleDefault();
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPx(100);
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(s.f.tree, &box);
    PrLayoutFontStyle font = Stage::font0();
    record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(s.f.tree, &font);
    PrLayoutEffectStyle scaled = prLayoutEffectStyleDefault();
    scaled.transform = prLayoutTransformFromAffine2(prAffine2Scale(PrVec2{0.5f, 0.5f}));
    record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(s.f.tree, &scaled);
    PrLayoutNode context = prLayoutNodeCreateElement(s.f.tree, s.container, prLayoutStyleIntern(s.f.tree, &record));
    s.box(context, 100);
    PrLayoutBoxStyle stacked = block(50);
    stacked.width = prLayoutLengthPx(100);
    stacked.position = PrLayoutPosition_Relative;
    stacked.zIndexed = 1;
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutNode later = s.add(context, stacked, nullptr, nullptr, &green);
    s.layout();
    CHECK(verified(s.f.tree));
    PrRect at = s.f.bounds(s.container);
    Array<uint8_t> pixels = render(s.f.tree, 800, 200);
    CHECK(pixel(pixels, 800, uint32_t(at.left) + 270, uint32_t(at.top) + 25) == "0 255 0 255");
    CHECK(pixel(pixels, 800, uint32_t(at.left) + 230, uint32_t(at.top) + 5) == "0 0 0 0");
    CHECK(s.f.hit(PrVec2{at.left + 270, at.top + 25}) == later);
    CHECK(s.f.hit(PrVec2{at.left + 230, at.top + 5}) != later);
}

TEST_CASE("a float after the line that ends a column starts the next, once, with the line after it below it") {
    // Columns 40px tall hold two lines each. The float follows the second line, so it goes to the top of the second
    // column, and the third line, as wide as the column, goes below it there.
    PrLayoutFragmentationStyle columns = Stage::counted(3);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 40, 10);
    PrLayoutNode paragraph = s.add(s.container, block());
    s.word(paragraph, 130);
    s.word(paragraph, 130);
    PrLayoutBoxStyle floatBox = block(20);
    floatBox.floating = PrLayoutFloat_Right;
    floatBox.width = prLayoutLengthPx(20);
    PrLayoutDecorationStyle green = background(PrColor{0, 1, 0, 1});
    PrLayoutNode floated = s.add(paragraph, floatBox, nullptr, nullptr, &green);
    PrLayoutNode third = s.word(paragraph, 130);
    s.word(paragraph, 130);
    s.layout();
    // The columns are 133.33px wide, 10px apart.
    CHECK(s.top(floated) == 0);
    CHECK(double(s.at(floated).right) == doctest::Approx(276.67).epsilon(0.001));
    CHECK(s.left(third) == doctest::Approx(143.33).epsilon(0.001));
    CHECK(s.top(third) == 20);
    Array<uint8_t> pixels = render(s.f.tree, 420, 40);
    CHECK(pixel(pixels, 420, 270, 10) == "0 255 0 255");
    CHECK(pixel(pixels, 420, 250, 10) == "0 0 0 0");
}

TEST_CASE("a float that outlasts its parent breaks where the column ends") {
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 60);
    PrLayoutNode parent = s.add(s.container, block());
    PrLayoutBoxStyle floatBox = block(100);
    floatBox.floating = PrLayoutFloat_Left;
    floatBox.width = prLayoutLengthPx(100);
    PrLayoutNode floated = s.add(parent, floatBox);
    s.word(parent, 50);
    s.layout();
    CHECK(s.height(parent) == 20);
    PrLayoutRect boxes[3];
    REQUIRE(prLayoutNodeBoxes(s.f.tree, floated, PrLayoutCoordinates_Viewport, boxes, 3) == 2);
    CHECK(prRectHeight(prLayoutRectToPx(boxes[0])) == 60);
    CHECK(prRectHeight(prLayoutRectToPx(boxes[1])) == 40);
}

TEST_CASE("a float of a fixed height takes only what is left of it in later columns, as its content goes on") {
    // Columns 100px tall that fill in order. The 150px float breaks at the first column's end and ends 50px into the
    // second. Its 250px child goes on into the third column, where the float holds it but has no height of its own.
    Stage s = Stage::filled();
    PrLayoutBoxStyle floatBox = block(150);
    floatBox.floating = PrLayoutFloat_Left;
    floatBox.width = prLayoutLengthPx(100);

    SUBCASE("its content goes on") {
        PrLayoutNode floated = s.add(s.container, floatBox);
        PrLayoutNode overflowing = s.add(floated, block(250));
        s.layout();
        PrRect pieces[4];
        REQUIRE(s.pieces(floated, pieces, 4) == 3);
        checkPiece(pieces[0], 0, 0, 100);
        checkPiece(pieces[1], 140, 0, 50);
        checkPiece(pieces[2], 280, 0, 0);
        REQUIRE(s.pieces(overflowing, pieces, 4) == 3);
        checkPiece(pieces[2], 280, 0, 50);
    }

    SUBCASE("content that it clips takes no room past it") {
        floatBox.overflowY = PrLayoutOverflow_Clip;
        PrLayoutNode floated = s.add(s.container, floatBox);
        PrLayoutNode clipped = s.add(floated, block(250));
        s.layout();
        PrRect pieces[4];
        REQUIRE(s.pieces(floated, pieces, 4) == 2);
        checkPiece(pieces[1], 140, 0, 50);
        CHECK(s.pieces(clipped, pieces, 4) == 2);
    }
}

TEST_CASE("a float that avoids breaking inside goes whole to the next column") {
    // In columns 200px tall, after a block 120px tall, a float 60% as tall as its parent, 120px, goes to the second
    // column.
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 200);
    PrLayoutNode parent = s.add(s.container, block(200));
    s.add(parent, block(120));
    PrLayoutBoxStyle floatBox = block();
    floatBox.height = prLayoutLengthPercent(60);
    floatBox.width = prLayoutLengthPx(100);
    floatBox.floating = PrLayoutFloat_Left;
    PrLayoutFragmentationStyle breaks = prLayoutFragmentationStyleDefault();
    breaks.breakInside = PrLayoutBreakInside_Avoid;
    PrLayoutNode floated = s.add(parent, floatBox, &breaks);
    s.layout();
    CHECK(s.left(floated) == 220);
    CHECK(s.top(floated) == 0);
    CHECK(s.height(floated) == 120);
    CHECK(prLayoutNodeBoxes(s.f.tree, floated, PrLayoutCoordinates_Viewport, nullptr, 0) == 1);
}

TEST_CASE("content that a resumed float pushes past a column's end goes on to the next column") {
    // A float as wide as the columns, 250px tall in columns 100px tall, fills the first two columns and half the third.
    // A box that avoids floats, and a line too wide beside it, go below it in the third.
    for (int variant = 0; variant < 2; ++variant) {
        CAPTURE(variant);
        PrLayoutFragmentationStyle columns = Stage::counted(3);
        columns.columnFill = PrLayoutColumnFill_Auto;
        Stage s(columns, 100, 0);
        PrLayoutBoxStyle floatBox = block(250);
        floatBox.floating = PrLayoutFloat_Left;
        floatBox.width = prLayoutLengthPx(100);
        s.add(s.container, floatBox);
        PrLayoutNode after;
        if (variant == 0) {
            PrLayoutBoxStyle root = block(20);
            root.display = PrLayoutDisplay_FlowRoot;
            root.width = prLayoutLengthPx(50);
            after = s.add(s.container, root);
        } else {
            PrLayoutNode paragraph = s.add(s.container, block());
            after = s.word(paragraph, 60);
        }
        s.layout();
        CHECK(s.left(after) == 280);
        CHECK(s.top(after) == 50);
    }
}

TEST_CASE("a break that a box forces after it goes before the float after it, which goes on with what follows") {
    const bool modes[] = {false, true};
    for (bool follows : modes) {
        CAPTURE(follows);
        Stage s = Stage::filled();
        PrLayoutFragmentationStyle breaks = prLayoutFragmentationStyleDefault();
        breaks.breakAfter = PrLayoutBreak_Column;
        s.box(s.container, 20, &breaks);
        PrLayoutBoxStyle floatBox = block(20);
        floatBox.floating = PrLayoutFloat_Left;
        floatBox.width = prLayoutLengthPx(50);
        PrLayoutNode floated = s.add(s.container, floatBox);
        PrLayoutNode next = follows ? s.box(s.container, 20) : kPrLayoutNodeNone;
        s.layout();
        CHECK(s.left(floated) == 140);
        CHECK(s.top(floated) == 0);
        // The box after it, 100px wide, does not fit beside it, and goes below it.
        if (follows) {
            CHECK(s.left(next) == 140);
            CHECK(s.top(next) == 20);
        }
    }
}

TEST_CASE("a break that a box forces after it goes before the float after it among white space, or ending a parent") {
    // White space that collapses away around the float makes no box; a parent that fits in the column still breaks
    // before its last float.
    const bool modes[] = {false, true};
    for (bool nested : modes) {
        CAPTURE(nested);
        Stage s = Stage::filled();
        PrLayoutNode parent = nested ? s.add(s.container, block()) : s.container;
        PrLayoutFragmentationStyle breaks = prLayoutFragmentationStyleDefault();
        breaks.breakAfter = PrLayoutBreak_Column;
        s.box(parent, 20, &breaks);
        s.f.text(parent, " ");
        PrLayoutBoxStyle floatBox = block(20);
        floatBox.floating = PrLayoutFloat_Left;
        floatBox.width = prLayoutLengthPx(50);
        PrLayoutNode floated = s.add(parent, floatBox);
        s.f.text(parent, " ");
        if (!nested)
            s.box(parent, 20);
        s.layout();
        CHECK(s.left(floated) == 140);
        CHECK(s.top(floated) == 0);
    }
}

TEST_CASE("a monolithic box or a tall line beside a float that resumes at a column's top goes to the next column") {
    // A float 100px tall breaks after 40px and resumes atop the second column, beside a box or a line 120px tall, which
    // a break before may send on: the float is content of the column.
    const bool modes[] = {false, true};
    for (bool line : modes) {
        CAPTURE(line);
        Stage s = Stage::filled();
        s.box(s.container, 60);
        PrLayoutBoxStyle floatBox = block(100);
        floatBox.floating = PrLayoutFloat_Left;
        floatBox.width = prLayoutLengthPx(50);
        s.add(s.container, floatBox);
        s.add(s.container, block(40));
        PrLayoutNode tall = line ? s.word(s.add(s.container, block()), 20, 120) : s.box(s.container, 120);
        s.layout();
        CHECK(s.left(tall) == 280);
        CHECK(s.top(tall) == 0);
    }
}

TEST_CASE("no column break is forced before a float, which only a page break may come before") {
    // A float with break-before: column after a block 50px tall in its parent, which fits in the column, and a float
    // with it between two lines, stay in the first column.
    for (int variant = 0; variant < 2; ++variant) {
        CAPTURE(variant);
        PrLayoutFragmentationStyle columns = Stage::counted(2);
        columns.columnFill = PrLayoutColumnFill_Auto;
        Stage s(columns, 200);
        PrLayoutNode parent = s.add(s.container, block());
        PrLayoutBoxStyle floatBox = block(20);
        floatBox.floating = PrLayoutFloat_Left;
        floatBox.width = prLayoutLengthPx(50);
        PrLayoutFragmentationStyle breaks = prLayoutFragmentationStyleDefault();
        breaks.breakBefore = PrLayoutBreak_Column;
        PrLayoutNode floated;
        if (variant == 0) {
            s.add(parent, block(50));
            floated = s.add(parent, floatBox, &breaks);
        } else {
            s.word(parent, 200);
            floated = s.add(parent, floatBox, &breaks);
            s.word(parent, 200);
        }
        s.layout();
        CHECK(s.left(floated) == 0);
        CHECK(s.top(floated) < 200);
    }
}

TEST_CASE("a break that widows move earlier takes back the floats of the lines after it") {
    // Columns 40px tall hold two lines each. The float, 50px tall, is on the second line, which widows: 2 moves to the
    // second column with the third. The float goes there with its line, whole and once.
    PrLayoutFragmentationStyle columns = Stage::counted(3);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 40, 0);
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    font.orphans = 1;
    font.widows = 2;
    PrLayoutNode paragraph = s.add(s.container, block(), nullptr, nullptr, nullptr, &font);
    s.word(paragraph, 100);
    PrLayoutNode second = s.word(paragraph, 100);
    PrLayoutBoxStyle floatBox = block(50);
    floatBox.floating = PrLayoutFloat_Right;
    floatBox.width = prLayoutLengthPx(20);
    PrLayoutNode floated = s.add(paragraph, floatBox);
    s.word(paragraph, 100);
    s.layout();
    CHECK(s.left(second) == 140);
    CHECK(s.top(second) == 0);
    PrLayoutRect boxes[4];
    uint32_t count = prLayoutNodeBoxes(s.f.tree, floated, PrLayoutCoordinates_Viewport, boxes, 4);
    CHECK(count == 2);
    PrRect first = prLayoutRectToPx(boxes[0]);
    CHECK(first.left == 260);
    CHECK(first.top == 0);
}

TEST_CASE("a monolithic float among lines that crosses a balanced column's end grows the columns to hold it") {
    // A block 60px tall, a float 40px tall among spaces, and a block 90px tall that clears it balance at 95px, where
    // the float goes on to the second column whole. The columns grow by what the float lacks, to 100px, where it fits
    // in the first and the cleared block fills the second: the float's room past the first column's end, which the
    // cleared block clears, is not content of that column.
    Stage s;
    s.add(s.container, block(60));
    s.f.text(s.container, " ");
    PrLayoutStyle record = prLayoutStyleDefault();
    PrLayoutBoxStyle floatBox = block(40);
    floatBox.width = prLayoutLengthPx(100);
    floatBox.floating = PrLayoutFloat_Left;
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(s.f.tree, &floatBox);
    PrLayoutNode floated = prLayoutNodeCreateReplaced(s.f.tree, s.container, prLayoutStyleIntern(s.f.tree, &record));
    prLayoutNodeSetNaturalSize(s.f.tree, floated, natural(100, 40));
    s.f.text(s.container, " ");
    PrLayoutBoxStyle cleared = block(90);
    cleared.clear = PrLayoutClear_Left;
    PrLayoutNode after = s.add(s.container, cleared);
    s.layout();
    CHECK(s.height(s.container) == 100);
    CHECK(s.left(floated) == 0);
    CHECK(s.left(after) > 100);
}

TEST_CASE("a container that a break before is avoided breaks inside, against what it avoids, rather than move on") {
    // In columns 100px tall, a nested multi-column container with break-before: avoid follows a box 70px tall. Its
    // first column begins with a block 60px tall that avoids breaking inside. A break before the container would
    // violate its break-before as a break inside the block violates its break-inside, so the block breaks in the 30px
    // left, and the block after the container starts the second column.
    PrLayoutFragmentationStyle columns = Stage::counted(2);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 100, 0);
    s.box(s.container, 70);
    PrLayoutFragmentationStyle inner = Stage::counted(5);
    inner.columnFill = PrLayoutColumnFill_Auto;
    inner.breakBefore = PrLayoutBreak_Avoid;
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    flex.columnGap = prLayoutLengthPx(0);
    PrLayoutNode multicol = s.add(s.container, block(), &inner, &flex);
    PrLayoutFragmentationStyle avoid = prLayoutFragmentationStyleDefault();
    avoid.breakInside = PrLayoutBreak_Avoid;
    s.add(multicol, block(60), &avoid);
    PrLayoutNode paragraph = s.add(multicol, block());
    for (int i = 0; i < 3; ++i)
        s.word(paragraph, 42, 30);
    PrLayoutNode last = s.add(s.container, block(100));
    s.layout();
    CHECK(s.left(multicol) == 0);
    CHECK(s.top(multicol) == 70);
    PrLayoutRect boxes[4];
    CHECK(prLayoutNodeBoxes(s.f.tree, last, PrLayoutCoordinates_Viewport, boxes, 4) == 1);
    CHECK(s.left(last) == 210);
    CHECK(s.top(last) == 0);
}

TEST_CASE("balanced columns grow to hold whole what avoids breaking inside, before breaking it") {
    // A block, or a float beside an empty line, 100px tall that avoids breaking inside, in three balanced columns.
    for (int variant = 0; variant < 2; ++variant) {
        CAPTURE(variant);
        Stage s(Stage::counted(3));
        PrLayoutFragmentationStyle avoid = prLayoutFragmentationStyleDefault();
        avoid.breakInside = PrLayoutBreak_Avoid;
        PrLayoutBoxStyle box = block(100);
        if (variant == 1) {
            s.f.text(s.container, " ");
            box.floating = PrLayoutFloat_Left;
            box.width = prLayoutLengthPx(100);
        }
        PrLayoutNode avoider = s.add(s.container, box, &avoid);
        s.layout();
        CHECK(s.height(s.container) == 100);
        PrLayoutRect boxes[4];
        CHECK(prLayoutNodeBoxes(s.f.tree, avoider, PrLayoutCoordinates_Viewport, boxes, 4) == 1);
    }
}

TEST_CASE("a float among lines that may not break where a column ends goes to the next column whole") {
    // A float 50px tall below a box 80px tall in columns 100px tall: a replaced float, or one that avoids breaking
    // inside.
    for (int variant = 0; variant < 2; ++variant) {
        CAPTURE(variant);
        PrLayoutFragmentationStyle columns = Stage::counted(2);
        columns.columnFill = PrLayoutColumnFill_Auto;
        Stage s(columns, 100, 0);
        s.add(s.container, block(80));
        s.f.text(s.container, " ");
        PrLayoutBoxStyle floatBox = block(50);
        floatBox.floating = PrLayoutFloat_Left;
        floatBox.width = prLayoutLengthPx(100);
        PrLayoutNode floated;
        if (variant == 0) {
            PrLayoutStyle record = prLayoutStyleDefault();
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(s.f.tree, &floatBox);
            floated = prLayoutNodeCreateReplaced(s.f.tree, s.container, prLayoutStyleIntern(s.f.tree, &record));
            prLayoutNodeSetNaturalSize(s.f.tree, floated, natural(100, 50));
        } else {
            PrLayoutFragmentationStyle avoid = prLayoutFragmentationStyleDefault();
            avoid.breakInside = PrLayoutBreak_Avoid;
            floated = s.add(s.container, floatBox, &avoid);
        }
        s.f.text(s.container, " ");
        s.layout();
        PrLayoutRect boxes[4];
        CHECK(prLayoutNodeBoxes(s.f.tree, floated, PrLayoutCoordinates_Viewport, boxes, 4) == 1);
        CHECK(s.left(floated) == 210);
        CHECK(s.top(floated) == 0);
    }
}

TEST_CASE("a float among lines that lands below another at a column's top, and may not break, goes to the next column") {
    // Two floats as wide as the columns' content, 50px and 80px tall, at the top of columns 100px tall: the second,
    // below the first, avoids breaking inside or is replaced.
    for (int variant = 0; variant < 2; ++variant) {
        CAPTURE(variant);
        PrLayoutFragmentationStyle columns = Stage::counted(3);
        columns.columnFill = PrLayoutColumnFill_Auto;
        Stage s(columns, 100, 0);
        PrLayoutNode paragraph = s.add(s.container, block());
        PrLayoutBoxStyle first = block(50);
        first.floating = PrLayoutFloat_Left;
        first.width = prLayoutLengthPx(140);
        s.add(paragraph, first);
        PrLayoutBoxStyle second = block(80);
        second.floating = PrLayoutFloat_Left;
        second.width = prLayoutLengthPx(140);
        PrLayoutNode floated;
        if (variant == 0) {
            PrLayoutFragmentationStyle avoid = prLayoutFragmentationStyleDefault();
            avoid.breakInside = PrLayoutBreakInside_Avoid;
            floated = s.add(paragraph, second, &avoid);
        } else {
            PrLayoutStyle record = prLayoutStyleDefault();
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(s.f.tree, &second);
            floated = prLayoutNodeCreateReplaced(s.f.tree, paragraph, prLayoutStyleIntern(s.f.tree, &record));
            prLayoutNodeSetNaturalSize(s.f.tree, floated, natural(140, 80));
        }
        s.word(paragraph, 10);
        s.layout();
        CHECK(prLayoutNodeBoxes(s.f.tree, floated, PrLayoutCoordinates_Viewport, nullptr, 0) == 1);
        CHECK(s.left(floated) == 140);
        CHECK(s.top(floated) == 0);
    }
}

TEST_CASE("a nested multi-column container keeps the outer balancing's record of what avoids breaking") {
    // Three balanced columns hold a block 300px tall that avoids breaking inside, then a nested multi-column container
    // 150px tall whose columns fill, then a block. The outer columns grow to 300px to hold the first block whole.
    Stage s(Stage::counted(3));
    PrLayoutFragmentationStyle avoid = prLayoutFragmentationStyleDefault();
    avoid.breakInside = PrLayoutBreakInside_Avoid;
    PrLayoutNode avoider = s.add(s.container, block(300), &avoid);
    s.add(s.container, block(10));
    PrLayoutFragmentationStyle inner = Stage::counted(2);
    inner.columnFill = PrLayoutColumnFill_Auto;
    PrLayoutNode multicol = s.add(s.container, block(150), &inner);
    s.add(multicol, block(200));
    s.add(s.container, block(100));
    s.layout();
    CHECK(s.height(s.container) == 300);
    CHECK(prLayoutNodeBoxes(s.f.tree, avoider, PrLayoutCoordinates_Viewport, nullptr, 0) == 1);
}

TEST_CASE("a parent that avoids breaking inside goes on with its float that crosses the column's end") {
    // After a block 20px tall in columns 100px tall, a parent 30px tall that avoids breaking inside holds a float 150px
    // tall. The parent goes to the second column, where the float breaks.
    PrLayoutFragmentationStyle columns = Stage::counted(3);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 100, 0);
    s.add(s.container, block(20));
    PrLayoutFragmentationStyle avoid = prLayoutFragmentationStyleDefault();
    avoid.breakInside = PrLayoutBreakInside_Avoid;
    PrLayoutNode parent = s.add(s.container, block(30), &avoid);
    PrLayoutBoxStyle floatBox = block(150);
    floatBox.floating = PrLayoutFloat_Left;
    floatBox.width = prLayoutLengthPx(50);
    PrLayoutNode floated = s.add(parent, floatBox);
    s.layout();
    CHECK(s.left(parent) == 140);
    CHECK(s.top(parent) == 0);
    PrLayoutRect boxes[3];
    REQUIRE(prLayoutNodeBoxes(s.f.tree, floated, PrLayoutCoordinates_Viewport, boxes, 3) == 2);
    CHECK(prRectHeight(prLayoutRectToPx(boxes[0])) == 100);
    CHECK(prRectHeight(prLayoutRectToPx(boxes[1])) == 50);
}

TEST_CASE("a box that a break before is avoided breaks inside, against what avoids it, in a block or its own context") {
    // A block 20px tall with break-after: avoid, then a box that holds a block 90px tall that avoids breaking inside,
    // in columns 100px tall. Both breaks would violate an avoid, so the inner block breaks in the 80px left. The box is
    // a block, or establishes its own formatting context.
    for (int variant = 0; variant < 2; ++variant) {
        CAPTURE(variant);
        PrLayoutFragmentationStyle columns = Stage::counted(3);
        columns.columnFill = PrLayoutColumnFill_Auto;
        Stage s(columns, 100, 0);
        PrLayoutFragmentationStyle after = prLayoutFragmentationStyleDefault();
        after.breakAfter = PrLayoutBreak_Avoid;
        s.add(s.container, block(20), &after);
        PrLayoutBoxStyle wrapper = block();
        if (variant == 1)
            wrapper.display = PrLayoutDisplay_FlowRoot;
        PrLayoutNode box = s.add(s.container, wrapper);
        PrLayoutFragmentationStyle avoid = prLayoutFragmentationStyleDefault();
        avoid.breakInside = PrLayoutBreakInside_Avoid;
        PrLayoutNode avoider = s.add(box, block(90), &avoid);
        s.layout();
        PrLayoutRect boxes[3];
        REQUIRE(prLayoutNodeBoxes(s.f.tree, avoider, PrLayoutCoordinates_Viewport, boxes, 3) == 2);
        PrRect first = prLayoutRectToPx(boxes[0]);
        CHECK(first.left == 0);
        CHECK(first.top == 20);
        CHECK(prRectHeight(first) == 80);
    }
}

TEST_CASE("a box that a break before is avoided goes on whole if it has no break inside and does not fit") {
    // A block 20px tall with break-after: avoid, then a box that holds one line 90px tall, in columns 100px tall. The
    // line would overflow the first column, so the box goes to the second, against the avoid. The box is a block, or
    // establishes its own formatting context.
    for (int variant = 0; variant < 2; ++variant) {
        CAPTURE(variant);
        PrLayoutFragmentationStyle columns = Stage::counted(3);
        columns.columnFill = PrLayoutColumnFill_Auto;
        Stage s(columns, 100, 0);
        PrLayoutFragmentationStyle after = prLayoutFragmentationStyleDefault();
        after.breakAfter = PrLayoutBreak_Avoid;
        s.add(s.container, block(20), &after);
        PrLayoutBoxStyle wrapper = block();
        if (variant == 1)
            wrapper.display = PrLayoutDisplay_FlowRoot;
        PrLayoutNode box = s.add(s.container, wrapper);
        PrLayoutNode word = s.word(box, 50, 90);
        s.layout();
        CHECK(s.left(word) == 140);
        CHECK(s.top(word) == 0);
    }
}

TEST_CASE("blocks in an inline box break across columns, and those after the break follow it") {
    // Three blocks 60px tall in an inline box, in columns 100px tall: the second breaks after 40px, and the third
    // follows the rest of it in the second column.
    PrLayoutFragmentationStyle columns = Stage::counted(3);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 100, 0);
    PrLayoutBoxStyle span = prLayoutBoxStyleDefault();
    span.display = PrLayoutDisplay_Inline;
    PrLayoutNode inlineBox = s.add(s.container, span);
    s.add(inlineBox, block(60));
    PrLayoutNode second = s.add(inlineBox, block(60));
    PrLayoutNode third = s.add(inlineBox, block(60));
    s.layout();
    PrLayoutRect boxes[3];
    REQUIRE(prLayoutNodeBoxes(s.f.tree, second, PrLayoutCoordinates_Viewport, boxes, 3) == 2);
    CHECK(prLayoutRectToPx(boxes[0]).top == 60);
    CHECK(prRectHeight(prLayoutRectToPx(boxes[0])) == 40);
    CHECK(prLayoutRectToPx(boxes[1]).left == 140);
    CHECK(prRectHeight(prLayoutRectToPx(boxes[1])) == 20);
    CHECK(s.left(third) == 140);
    CHECK(s.top(third) == 20);
}

TEST_CASE("a break is forced before a block in an inline box, after a block in another") {
    // Two inline boxes that each hold a block 20px tall with break-before: column.
    PrLayoutFragmentationStyle columns = Stage::counted(3);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 100, 0);
    PrLayoutBoxStyle span = prLayoutBoxStyleDefault();
    span.display = PrLayoutDisplay_Inline;
    PrLayoutFragmentationStyle breaks = prLayoutFragmentationStyleDefault();
    breaks.breakBefore = PrLayoutBreak_Column;
    PrLayoutNode first = s.add(s.add(s.container, span), block(20), &breaks);
    PrLayoutNode second = s.add(s.add(s.container, span), block(20), &breaks);
    s.layout();
    CHECK(s.left(first) == 0);
    CHECK(s.left(second) == 140);
    CHECK(s.top(second) == 0);
}

TEST_CASE("the lines between blocks in an inline box are a sibling of the blocks, which breaks fall before and after") {
    PrLayoutBoxStyle span = prLayoutBoxStyleDefault();
    span.display = PrLayoutDisplay_Inline;
    SUBCASE("a break after a block goes before the lines after it") {
        Stage s = Stage::filled();
        PrLayoutFragmentationStyle breaks = prLayoutFragmentationStyleDefault();
        breaks.breakAfter = PrLayoutBreak_Column;
        PrLayoutNode inlineBox = s.add(s.container, span);
        s.add(inlineBox, block(20), &breaks);
        PrLayoutNode word = s.word(inlineBox, 10);
        PrLayoutNode next = s.add(inlineBox, block(20));
        s.layout();
        CHECK(s.left(word) == 140);
        CHECK(s.top(word) == 0);
        CHECK(s.left(next) == 140);
        CHECK(s.top(next) == 20);
    }
    SUBCASE("a break before a block goes after the lines before it") {
        Stage s = Stage::filled();
        PrLayoutNode inlineBox = s.add(s.container, span);
        PrLayoutNode word = s.word(inlineBox, 10);
        PrLayoutFragmentationStyle breaks = before(PrLayoutBreak_Column);
        PrLayoutNode next = s.add(inlineBox, block(20), &breaks);
        s.layout();
        CHECK(s.left(word) == 0);
        CHECK(s.left(next) == 140);
        CHECK(s.top(next) == 0);
    }
}

TEST_CASE("a block in an inline box whose block-start edges alone fill a column has a row in it") {
    Stage s = Stage::filled();
    PrLayoutBoxStyle span = prLayoutBoxStyleDefault();
    span.display = PrLayoutDisplay_Inline;
    PrLayoutNode inlineBox = s.add(s.container, span);
    PrLayoutBoxStyle padded = block();
    padded.padding[PrRectSide_Top] = prLayoutLengthPx(150);
    s.add(s.add(inlineBox, padded), block(20));
    s.layout();
    PrRect pieces[8];
    uint32_t count = s.pieces(inlineBox, pieces, 8);
    REQUIRE(count >= 2);
    uint32_t rows[3] = {};
    for (uint32_t i = 0; i < count && i < 8; ++i) {
        if (pieces[i].bottom - pieces[i].top > 0)
            ++rows[uint32_t(pieces[i].left / 140)];
    }
    CHECK(rows[0] == 1);
    CHECK(rows[1] == 1);
}

TEST_CASE("an inline box with blocks inside it reports its parts and rows in every column it reaches") {
    // An inline box holds words 10px tall between blocks 25px and 20px tall, in columns 30px tall: it opens in the
    // first column, among the lines of an anonymous block in the column, and reaches the third.
    PrLayoutFragmentationStyle columns = Stage::counted(3);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 30, 0);
    PrLayoutBoxStyle span = prLayoutBoxStyleDefault();
    span.display = PrLayoutDisplay_Inline;
    PrLayoutNode inlineBox = s.add(s.container, span);
    s.word(inlineBox, 10, 10);
    s.add(inlineBox, block(25));
    s.word(inlineBox, 10, 10);
    s.add(inlineBox, block(20));
    s.word(inlineBox, 10, 10);
    s.layout();
    PrLayoutRect boxes[16];
    uint32_t count = prLayoutNodeBoxes(s.f.tree, inlineBox, PrLayoutCoordinates_Viewport, boxes, 16);
    uint32_t inColumn[3] = {};
    for (uint32_t i = 0; i < count && i < 16; ++i)
        ++inColumn[uint32_t(prLayoutRectToPx(boxes[i]).left / 140)];
    CHECK(inColumn[0] == 2);
    CHECK(inColumn[1] == 3);
    CHECK(inColumn[2] == 2);
}

TEST_CASE("an inline box in a block that columns split reports its parts in each piece of the block") {
    // A paragraph of six lines in columns that hold two each: the inline box that holds the lines has a part on each.
    PrLayoutFragmentationStyle columns = Stage::counted(3);
    columns.columnFill = PrLayoutColumnFill_Auto;
    Stage s(columns, 40, 0);
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    font.orphans = 1;
    font.widows = 1;
    PrLayoutNode paragraph = s.add(s.container, block(), nullptr, nullptr, nullptr, &font);
    PrLayoutBoxStyle span = prLayoutBoxStyleDefault();
    span.display = PrLayoutDisplay_Inline;
    PrLayoutNode inlineBox = s.add(paragraph, span);
    for (int i = 0; i < 6; ++i)
        s.word(inlineBox, 130, 10);
    s.layout();
    PrLayoutRect boxes[16];
    uint32_t count = prLayoutNodeBoxes(s.f.tree, inlineBox, PrLayoutCoordinates_Viewport, boxes, 16);
    REQUIRE(count == 6);
    uint32_t inColumn[3] = {};
    for (uint32_t i = 0; i < count; ++i)
        ++inColumn[uint32_t(prLayoutRectToPx(boxes[i]).left / 140)];
    CHECK(inColumn[0] == 2);
    CHECK(inColumn[1] == 2);
    CHECK(inColumn[2] == 2);
}

TEST_CASE("block-start border and padding go whole with the content after them, unless only they fit") {
    PrLayoutBoxStyle padded = block();
    padded.padding[PrRectSide_Top] = prLayoutLengthPx(80);
    SUBCASE("after content in the column, the box goes to the next column") {
        Stage s = Stage::filled();
        s.box(s.container, 50);
        PrLayoutNode box = s.add(s.container, padded);
        s.add(box, block(100));
        s.layout();
        PrRect pieces[4];
        REQUIRE(s.pieces(box, pieces, 4) == 2);
        checkPiece(pieces[0], 140, 0, 100);
        checkPiece(pieces[1], 280, 0, 80);
    }
    SUBCASE("at the top of a column, edges taller than the column hold it alone, and the content goes on") {
        Stage s = Stage::filled();
        padded.padding[PrRectSide_Top] = prLayoutLengthPx(150);
        PrLayoutNode box = s.add(s.container, padded);
        PrLayoutNode content = s.add(box, block(100));
        s.layout();
        PrRect pieces[4];
        REQUIRE(s.pieces(box, pieces, 4) == 2);
        checkPiece(pieces[0], 0, 0, 150);
        checkPiece(pieces[1], 140, 0, 100);
        CHECK(s.left(content) == 140);
        CHECK(s.top(content) == 0);
    }
    SUBCASE("a balanced column set grows to hold the edges with the content after them") {
        PrLayoutFragmentationStyle columns = Stage::counted(10);
        Stage s(columns, -1, 0);
        PrLayoutBoxStyle edged = block();
        edged.padding[PrRectSide_Top] = prLayoutLengthPx(40);
        PrLayoutNode box = s.add(s.container, edged);
        s.add(box, block(20));
        s.add(box, block(20));
        s.layout();
        CHECK(s.height(s.container) == 60);
    }
    SUBCASE("a balanced column set grows to hold the edges with the line or the box that avoids floats after them") {
        const bool modes[] = {true, false};
        for (bool lines : modes) {
            CAPTURE(lines);
            PrLayoutFragmentationStyle columns = Stage::counted(10);
            Stage s(columns, -1, 0);
            PrLayoutBoxStyle edged = block();
            edged.padding[PrRectSide_Top] = prLayoutLengthPx(40);
            PrLayoutNode box = s.add(s.container, edged);
            PrLayoutBoxStyle root = block(20);
            root.display = PrLayoutDisplay_FlowRoot;
            if (lines)
                s.word(box, 10);
            else
                s.add(box, root);
            s.add(box, block(20));
            s.layout();
            CHECK(s.height(s.container) == 60);
        }
    }
}

TEST_CASE("block-end border and padding go whole, after the last child that a break may go before them") {
    PrLayoutBoxStyle padded = block();
    padded.padding[PrRectSide_Bottom] = prLayoutLengthPx(40);
    SUBCASE("the break goes before the last child, which goes on with the edges") {
        Stage s = Stage::filled();
        PrLayoutNode box = s.add(s.container, padded);
        s.box(box, 40);
        PrLayoutNode last = s.box(box, 40);
        s.layout();
        CHECK(s.left(last) == 140);
        CHECK(s.top(last) == 0);
        PrRect pieces[4];
        REQUIRE(s.pieces(box, pieces, 4) == 2);
        checkPiece(pieces[0], 0, 0, 100);
        checkPiece(pieces[1], 140, 0, 80);
    }
    SUBCASE("after content in the column, a box with no break before its edges goes to the next column") {
        Stage s = Stage::filled();
        s.box(s.container, 60);
        PrLayoutNode box = s.add(s.container, padded);
        s.word(box, 100, 30);
        s.layout();
        PrRect pieces[4];
        REQUIRE(s.pieces(box, pieces, 4) == 1);
        checkPiece(pieces[0], 140, 0, 70);
    }
    SUBCASE("a break before the box goes against the break values that avoid it before a last resort") {
        Stage s = Stage::filled();
        PrLayoutFragmentationStyle avoids = prLayoutFragmentationStyleDefault();
        avoids.breakAfter = PrLayoutBreak_Avoid;
        s.box(s.container, 60, &avoids);
        PrLayoutNode box = s.add(s.container, padded);
        s.box(box, 30);
        s.layout();
        PrRect pieces[4];
        REQUIRE(s.pieces(box, pieces, 4) == 1);
        checkPiece(pieces[0], 140, 0, 70);
    }
    SUBCASE("at the top of a column, the break goes before the edges as a last resort") {
        Stage s = Stage::filled();
        PrLayoutNode box = s.add(s.container, padded);
        s.box(box, 80);
        s.layout();
        PrRect pieces[4];
        REQUIRE(s.pieces(box, pieces, 4) == 2);
        checkPiece(pieces[0], 0, 0, 80);
        checkPiece(pieces[1], 140, 0, 40);
    }
    SUBCASE("edges taller than a column overflow the column after the content") {
        Stage s = Stage::filled();
        padded.padding[PrRectSide_Bottom] = prLayoutLengthPx(150);
        PrLayoutNode box = s.add(s.container, padded);
        s.box(box, 40);
        PrLayoutNode after = s.box(s.container, 10);
        s.layout();
        PrRect pieces[4];
        REQUIRE(s.pieces(box, pieces, 4) == 2);
        checkPiece(pieces[0], 0, 0, 40);
        checkPiece(pieces[1], 140, 0, 150);
        CHECK(s.left(after) == 280);
    }
    SUBCASE("a box taller than its content breaks where its content box ends") {
        Stage s = Stage::filled();
        padded.height = prLayoutLengthPx(90);
        PrLayoutNode box = s.add(s.container, padded);
        s.box(box, 40);
        s.layout();
        PrRect pieces[4];
        REQUIRE(s.pieces(box, pieces, 4) == 2);
        checkPiece(pieces[0], 0, 0, 90);
        checkPiece(pieces[1], 140, 0, 40);
    }
    SUBCASE("a balanced column set grows to hold the edges with the content before them") {
        PrLayoutFragmentationStyle columns = Stage::counted(10);
        Stage s(columns, -1, 0);
        PrLayoutBoxStyle edged = block();
        edged.padding[PrRectSide_Top] = prLayoutLengthPx(20);
        edged.padding[PrRectSide_Bottom] = prLayoutLengthPx(20);
        edged.border[PrRectSide_Top] = prLayoutUnitFromPx(20);
        edged.border[PrRectSide_Bottom] = prLayoutUnitFromPx(20);
        PrLayoutNode box = s.add(s.container, edged);
        s.add(box, block(20));
        s.layout();
        CHECK(s.height(s.container) == 100);
    }
}

TEST_CASE("an unforced break truncates the margins after it before the content after it is laid out") {
    SUBCASE("a box that goes to the next column fills it") {
        Stage s = Stage::filled();
        s.box(s.container, 90);
        PrLayoutBoxStyle margined = block();
        margined.margin[PrRectSide_Top] = prLayoutLengthPx(20);
        PrLayoutNode box = s.add(s.container, margined);
        s.add(box, block(150));
        s.layout();
        PrRect pieces[4];
        REQUIRE(s.pieces(box, pieces, 4) == 2);
        checkPiece(pieces[0], 140, 0, 100);
        checkPiece(pieces[1], 280, 0, 50);
    }
    SUBCASE("so are the margins that collapse through its block-start edge") {
        Stage s = Stage::filled();
        s.box(s.container, 90);
        PrLayoutBoxStyle margined = block();
        margined.margin[PrRectSide_Top] = prLayoutLengthPx(10);
        PrLayoutNode box = s.add(s.container, margined);
        PrLayoutBoxStyle first = block(150);
        first.margin[PrRectSide_Top] = prLayoutLengthPx(30);
        PrLayoutNode inner = s.add(box, first);
        s.layout();
        PrRect pieces[4];
        REQUIRE(s.pieces(box, pieces, 4) == 2);
        checkPiece(pieces[0], 140, 0, 100);
        checkPiece(pieces[1], 280, 0, 50);
        CHECK(s.top(inner) == 0);
    }
    SUBCASE("a formatting context root that resumes has no block-start margin") {
        Stage s = Stage::filled();
        s.box(s.container, 90);
        PrLayoutBoxStyle root = block();
        root.display = PrLayoutDisplay_FlowRoot;
        root.margin[PrRectSide_Top] = prLayoutLengthPx(20);
        PrLayoutNode box = s.add(s.container, root);
        s.add(box, block(150));
        s.layout();
        PrRect pieces[4];
        REQUIRE(s.pieces(box, pieces, 4) == 2);
        checkPiece(pieces[0], 140, 0, 100);
        checkPiece(pieces[1], 280, 0, 50);
    }
}

TEST_CASE("a multi-column container that an outer column breaks gives the outer set what its columns need") {
    // Each inner container balances six boxes 20 px tall over three columns, 40 px tall. The first has a margin of 20
    // px, and the outer set balances 140 px over three columns: the second and third inner containers share the second
    // column and the third, breaking between their rows of boxes.
    PrLayoutFragmentationStyle columns = Stage::counted(3);
    Stage s(columns, -1, 0);
    PrLayoutFragmentationStyle innerColumns = Stage::counted(3);
    PrLayoutNode inner[3];
    for (uint32_t i = 0; i < 3; ++i) {
        PrLayoutBoxStyle box = block();
        if (i == 0)
            box.margin[PrRectSide_Top] = prLayoutLengthPx(20);
        PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
        flex.columnGap = prLayoutLengthPx(0);
        inner[i] = s.add(s.container, box, &innerColumns, &flex);
        for (uint32_t k = 0; k < 6; ++k)
            s.box(inner[i], 20);
    }
    s.layout();
    CHECK(s.height(s.container) == 60);
}

TEST_CASE("a box that a column break crosses ends at the break, and its block-end margin goes with its last piece") {
    Stage s;
    PrLayoutBoxStyle spaced = block(100);
    setMargins(spaced, 0, 16);
    PrLayoutNode tall = s.add(s.container, spaced);
    s.layout();
    // The box and its margin are 116px tall, which balance at 58px: the first piece fills its column, and the second
    // piece and the margin fill the next.
    CHECK(s.height(s.container) == 58);
    CHECK(s.height(tall) == 58);
}

TEST_CASE("the margin before an unforced column break takes no room in the column") {
    Stage s;
    PrLayoutNode boxes[3] = {
        s.box(s.container, 160, nullptr, 16), s.box(s.container, 40, nullptr, 16),
        s.box(s.container, 100, nullptr, 16),
    };
    s.layout();
    // The content is 348px tall, which balances at 174px. The first box ends the first column 160px down, and its
    // margin is truncated at the break, so the column needs no more room.
    CHECK(s.height(s.container) == 174);
    CHECK(s.left(boxes[1]) == 220);
    CHECK(s.top(boxes[1]) == 0);
    CHECK(s.top(boxes[2]) == 56);
}

TEST_CASE("the margin before a forced column break takes no room in the column") {
    Stage s;
    PrLayoutFragmentationStyle breaks = prLayoutFragmentationStyleDefault();
    breaks.breakBefore = PrLayoutBreak_Column;
    s.box(s.container, 120, nullptr, 16);
    PrLayoutNode second = s.box(s.container, 100, &breaks);
    s.layout();
    // The break after the first box is forced. The margin before it is truncated, so the first column, the taller,
    // holds 120px.
    CHECK(s.height(s.container) == 120);
    CHECK(s.left(second) == 220);
    CHECK(s.top(second) == 0);
}
