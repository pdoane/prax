// The styler: layout asks its client to style the content of each size query container for the container's content box,
// as it reaches the container, and lays the content out in those styles.

#include "layout/tests/layout_fixture.h"

namespace pr_impl {

namespace {

// A client's styler. It records each call, and styles a container's content by `rule` when the content is not already
// in the styles of the state that the call gives.
struct Styler {
    struct Call {
        PrLayoutNode container;
        PrVec2 box;     // the content box, in px
        PrLayoutQueryAxisFlags axes;
    };

    Fixture* PR_NULLABLE f = nullptr;
    Array<Call> calls;
    Array<Call> styled;     // the state that each container's content is in
    void (*rule)(Styler& s, PrLayoutNode container, PrVec2 box) = nullptr;

    PrLayoutStyler desc() { return PrLayoutStyler{.context = this, .styleContents = call}; }

    static void call(void* PR_NULLABLE context, PrLayoutNode container, const PrLayoutQueryState* state) {
        Styler& s = *static_cast<Styler*>(context);
        PrVec2 box = prLayoutVecToPx(state->contentBox);
        s.calls.push(Call{container, box, state->axes});
        for (Call& c : s.styled) {
            if (c.container != container)
                continue;
            if (c.box == box && c.axes == state->axes)
                return;
            c.box = box;
            c.axes = state->axes;
            s.rule(s, container, box);
            return;
        }
        s.styled.push(Call{container, box, state->axes});
        s.rule(s, container, box);
    }

    // Returns the axes of the state that the content of `container` is in.
    PrLayoutQueryAxisFlags axesOf(PrLayoutNode container) const {
        for (const Call& c : styled) {
            if (c.container == container)
                return c.axes;
        }
        FAIL("the container was never styled");
        return 0;
    }

    // Returns the state that the content of `container` is in.
    PrVec2 stateOf(PrLayoutNode container) const {
        for (const Call& c : styled) {
            if (c.container == container)
                return c.box;
        }
        FAIL("the container was never styled");
        return {};
    }

    // Forgets the state that the content of `container` is in, as a client does when it has a change to apply to it.
    void forget(PrLayoutNode container) {
        for (uint32_t i = 0; i < styled.count(); ++i) {
            if (styled[i].container == container) {
                styled.erase(i);
                return;
            }
        }
    }

    // Sets the record of `node` to a block box of `height`.
    void setHeight(PrLayoutNode node, float height) {
        PrLayoutStyleIndex style = f->style(block(height));
        prLayoutNodeSetStyle(f->tree, node, style);
    }
};

// A tree whose styler is `s`.
struct StyledFixture {
    Styler s;
    Fixture f{false, s.desc()};

    StyledFixture() { s.f = &f; }
};

// Returns a block box that is a size query container of `type`, with the size containment that the type gives.
PrLayoutBoxStyle queryBox(PrLayoutContainerType type) {
    PrLayoutBoxStyle box = block();
    box.containerType = type;
    box.containInline = 1;
    box.containBlock = type == PrLayoutContainerType_Size;
    return box;
}

// Returns the box with `padding` px on each side.
PrLayoutBoxStyle padded(PrLayoutBoxStyle box, float padding) {
    for (PrLayoutLength& side : box.padding)
        side = prLayoutLengthPx(padding);
    return box;
}

// The rule that sets the height of the container's first child to half its content box's width.
void halfWidth(Styler& s, PrLayoutNode container, PrVec2 box) {
    s.setHeight(prLayoutNodeFirstChild(s.f->tree, container), box.x / 2);
}

float heightOf(Fixture& f, PrLayoutNode node) {
    PrRect r = f.bounds(node);
    return r.bottom - r.top;
}

float widthOf(Fixture& f, PrLayoutNode node) {
    PrRect r = f.bounds(node);
    return r.right - r.left;
}

// Creates an element under `parent` with the groups given.
PrLayoutNode elementWith(Fixture& f, PrLayoutNode parent, const PrLayoutBoxStyle& box,
        const PrLayoutGridStyle* PR_NULLABLE grid = nullptr, const PrLayoutFlexStyle* PR_NULLABLE flex = nullptr,
        const PrLayoutFragmentationStyle* PR_NULLABLE fragmentation = nullptr) {
    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
    if (grid != nullptr)
        record.groups[PrLayoutGroup_Grid] = prLayoutGridStyleIntern(f.tree, grid);
    if (flex != nullptr)
        record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(f.tree, flex);
    if (fragmentation != nullptr)
        record.groups[PrLayoutGroup_Table] = fragmentationGroup(f.tree, *fragmentation);
    return prLayoutNodeCreateElement(f.tree, parent, prLayoutStyleIntern(f.tree, &record));
}

// Returns a grid group whose columns are the tracks of `list`.
PrLayoutGridStyle gridOf(Fixture& f, Span<const PrLayoutGridTrack> list) {
    PrLayoutGridTrackList desc{.tracks = list.data(), .trackCount = list.count()};
    PrLayoutGridStyle grid = prLayoutGridStyleDefault();
    grid.templateColumns = prLayoutGridTracksIntern(f.tree, &desc);
    return grid;
}

PrLayoutGridTrack trackPx(float px) {
    return PrLayoutGridTrack{prLayoutTrackBreadthPx(px), prLayoutTrackBreadthPx(px), prLayoutLengthPx(0)};
}

// The rule of the containers in many contexts: the first child's height follows the content box's width, and a text
// node comes and goes at a width, so that the styler grows the tree's tables as layout runs.
void stepped(Styler& s, PrLayoutNode container, PrVec2 box) {
    PrLayoutTree* tree = s.f->tree;
    PrLayoutNode first = prLayoutNodeFirstChild(tree, container);
    s.setHeight(first, float(int(box.x / 20)) * 5);
    PrLayoutNode text = prLayoutNodeNextSibling(tree, first);
    if (box.x > 100 && text == kPrLayoutNodeNone) {
        prLayoutNodeCreateText(tree, container, "wide enough for words");
        PrLayoutBoxStyle styled = block(float(int(box.x)) / 7);
        prLayoutNodeCreateElement(tree, container, s.f->style(styled));
        // A grid of a template that no other box has, which the styler interns as layout runs.
        PrLayoutBoxStyle grid = block();
        grid.display = PrLayoutDisplay_Grid;
        const PrLayoutGridTrack tracks[] = {trackPx(float(int(box.x / 3))), trackPx(10)};
        PrLayoutGridStyle template_ = gridOf(*s.f, tracks);
        PrLayoutNode g = elementWith(*s.f, container, grid, &template_);
        prLayoutNodeCreateText(tree, g, "in a grid");
    } else if (box.x <= 100) {
        while (text != kPrLayoutNodeNone) {
            prLayoutTreeErase(tree, text);
            text = prLayoutNodeNextSibling(tree, first);
        }
    }
}

// Creates an inline-size container under `parent` styled by `box` and returns it.
PrLayoutNode queriedIn(Fixture& f, PrLayoutNode parent, PrLayoutBoxStyle box,
        const PrLayoutFlexStyle* PR_NULLABLE flex = nullptr) {
    box.containerType = PrLayoutContainerType_InlineSize;
    box.containInline = 1;
    PrLayoutNode node = f.element(parent, box, nullptr, nullptr, nullptr, flex);
    f.element(node, block(1));
    return node;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("layout styles a size query container's content for its content box before it lays the content out") {
    StyledFixture t;
    Fixture& f = t.f;
    t.s.rule = halfWidth;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode inlineSize = f.element(root, padded(queryBox(PrLayoutContainerType_InlineSize), 10));
    PrLayoutNode first = f.element(inlineSize, block(1));
    PrLayoutBoxStyle sized = padded(queryBox(PrLayoutContainerType_Size), 10);
    sized.height = prLayoutLengthPx(100);
    PrLayoutNode size = f.element(root, sized);
    PrLayoutNode second = f.element(size, block(1));
    f.layout(px(400, 300));
    // An inline-size container is queried in its inline axis alone. Its content then sizes it in its block axis.
    CHECK(t.s.stateOf(inlineSize) == PrVec2{380, 0});
    CHECK(t.s.axesOf(inlineSize) == PrLayoutQueryAxisFlag_Width);
    CHECK(heightOf(f, first) == 190);
    CHECK(heightOf(f, inlineSize) == 210);
    // A size container is queried in both axes, in which its size containment decides its size without its content.
    CHECK(t.s.stateOf(size) == PrVec2{380, 100});
    CHECK(t.s.axesOf(size) == (PrLayoutQueryAxisFlag_Width | PrLayoutQueryAxisFlag_Height));
    CHECK(heightOf(f, second) == 190);
    CHECK(heightOf(f, size) == 120);
    CHECK(verified(f.tree));
}

TEST_CASE("a size query container in a vertical writing mode is queried by its physical content box") {
    StyledFixture t;
    Fixture& f = t.f;
    t.s.rule = [](Styler& s, PrLayoutNode container, PrVec2 box) {
        PrLayoutBoxStyle child = block();
        child.width = prLayoutLengthPx(box.y / 2);
        prLayoutNodeSetStyle(s.f->tree, prLayoutNodeFirstChild(s.f->tree, container), s.f->style(child));
    };
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle vertical = queryBox(PrLayoutContainerType_InlineSize);
    vertical.height = prLayoutLengthPx(200);
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    font.writingMode = PrLayoutWritingMode_VerticalRl;
    PrLayoutNode queried = f.element(root, vertical, nullptr, nullptr, &font);
    PrLayoutNode child = f.element(queried, block());
    f.layout(px(400, 300));
    // Its inline axis is vertical, so its inline size is its height.
    CHECK(t.s.stateOf(queried) == PrVec2{0, 200});
    CHECK(t.s.axesOf(queried) == PrLayoutQueryAxisFlag_Height);
    CHECK(widthOf(f, child) == 100);
    CHECK(verified(f.tree));
}

TEST_CASE("a size query container is styled again when its content box changes, and only then") {
    StyledFixture t;
    Fixture& f = t.f;
    t.s.rule = halfWidth;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode queried = f.element(root, padded(queryBox(PrLayoutContainerType_InlineSize), 10));
    PrLayoutNode child = f.element(queried, block(1));
    PrLayoutNode sibling = f.element(root, block(10));
    f.layout(px(400, 300));
    uint32_t calls = t.s.calls.count();
    // A change elsewhere leaves the container's layout in place, and its content as it was styled.
    t.s.setHeight(sibling, 20);
    f.layout(px(400, 300));
    CHECK(t.s.calls.count() == calls);
    CHECK(heightOf(f, child) == 190);
    f.layout(px(200, 300));
    CHECK(t.s.stateOf(queried) == PrVec2{180, 0});
    CHECK(heightOf(f, child) == 90);
    CHECK(heightOf(f, queried) == 110);
    CHECK(verified(f.tree));
}

TEST_CASE("a size query container whose content is to be restyled is laid out again in a box that did not change") {
    StyledFixture t;
    Fixture& f = t.f;
    static float scale = 0.5f;
    t.s.rule = [](Styler& s, PrLayoutNode container, PrVec2 box) {
        s.setHeight(prLayoutNodeFirstChild(s.f->tree, container), box.x * scale);
    };
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode queried = f.element(root, queryBox(PrLayoutContainerType_InlineSize));
    PrLayoutNode child = f.element(queried, block(1));
    f.layout(px(400, 300));
    CHECK(heightOf(f, child) == 200);
    scale = 0.25f;
    t.s.forget(queried);
    prLayoutNodeRestyleContents(f.tree, queried);
    f.layout(px(400, 300));
    CHECK(heightOf(f, child) == 100);
    CHECK(heightOf(f, queried) == 100);
    scale = 0.5f;
    CHECK(verified(f.tree));
}

TEST_CASE("a scroll container's content is styled for the room that its scrollbars leave it") {
    StyledFixture t;
    Fixture& f = t.f;
    prLayoutTreeSetScrollbarKind(f.tree, PrLayoutScrollbarKind_Room);
    // Content too tall for the box at its full width, which a scrollbar narrows, is short enough there.
    t.s.rule = [](Styler& s, PrLayoutNode container, PrVec2 box) {
        s.setHeight(prLayoutNodeFirstChild(s.f->tree, container), box.x > 390 ? 200 : 50);
    };
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scrolls = queryBox(PrLayoutContainerType_InlineSize);
    scrolls.overflowX = PrLayoutOverflow_Auto;
    scrolls.overflowY = PrLayoutOverflow_Auto;
    scrolls.height = prLayoutLengthPx(100);
    PrLayoutNode queried = f.element(root, scrolls);
    PrLayoutNode child = f.element(queried, block(1));
    f.layout(px(400, 300));
    // The scrollbar that the first layout needed stays, so that the room does not flip back and forth, and the content
    // ends styled for the room that it leaves.
    CHECK(t.s.stateOf(queried) == PrVec2{400 - kPrLayoutScrollbarWidth, 0});
    CHECK(heightOf(f, child) == 50);
    CHECK(widthOf(f, child) == 400 - kPrLayoutScrollbarWidth);
    CHECK(verified(f.tree));
}

TEST_CASE("a styler's change to a container in a container's content is laid out with its own content's styles") {
    StyledFixture t;
    Fixture& f = t.f;
    static PrLayoutNode outer = kPrLayoutNodeNone;
    t.s.rule = [](Styler& s, PrLayoutNode container, PrVec2 box) {
        PrLayoutNode first = prLayoutNodeFirstChild(s.f->tree, container);
        if (container != outer) {
            s.setHeight(first, box.x / 2);
            return;
        }
        PrLayoutBoxStyle inner = padded(queryBox(PrLayoutContainerType_InlineSize), 10);
        inner.width = prLayoutLengthPx(box.x / 2);
        prLayoutNodeSetStyle(s.f->tree, first, s.f->style(inner));
    };
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    outer = f.element(root, padded(queryBox(PrLayoutContainerType_InlineSize), 10));
    PrLayoutNode inner = f.element(outer, padded(queryBox(PrLayoutContainerType_InlineSize), 10));
    PrLayoutNode child = f.element(inner, block(1));
    f.layout(px(400, 300));
    CHECK(t.s.stateOf(outer) == PrVec2{380, 0});
    CHECK(t.s.stateOf(inner) == PrVec2{190, 0});
    CHECK(heightOf(f, child) == 95);
    CHECK(heightOf(f, outer) == 135);
    f.layout(px(200, 300));
    CHECK(t.s.stateOf(inner) == PrVec2{90, 0});
    CHECK(heightOf(f, child) == 45);
    CHECK(verified(f.tree));
    outer = kPrLayoutNodeNone;
}

TEST_CASE("a box out of flow in a container that does not hold it is laid out in its new style by its holder") {
    StyledFixture t;
    Fixture& f = t.f;
    t.s.rule = [](Styler& s, PrLayoutNode container, PrVec2 box) {
        PrLayoutBoxStyle positioned = block(box.x / 4);
        positioned.position = PrLayoutPosition_Absolute;
        positioned.width = prLayoutLengthPx(10);
        prLayoutNodeSetStyle(s.f->tree, prLayoutNodeFirstChild(s.f->tree, container), s.f->style(positioned));
    };
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    // Size containment does not make the container hold the boxes out of flow in it. The initial containing block does.
    PrLayoutBoxStyle queried = queryBox(PrLayoutContainerType_InlineSize);
    queried.margin[PrRectSide_Left] = prLayoutLengthPx(20);
    PrLayoutNode c = f.element(root, queried);
    PrLayoutBoxStyle start = block(1);
    start.position = PrLayoutPosition_Absolute;
    PrLayoutNode positioned = f.element(c, start);
    f.layout(px(400, 300));
    CHECK(heightOf(f, positioned) == 95);
    f.layout(px(200, 300));
    CHECK(heightOf(f, positioned) == 45);
    CHECK(verified(f.tree));
}

TEST_CASE("a styler creates and erases the nodes of a container's content") {
    StyledFixture t;
    Fixture& f = t.f;
    t.s.rule = [](Styler& s, PrLayoutNode container, PrVec2 box) {
        PrLayoutTree* tree = s.f->tree;
        PrLayoutNode first = prLayoutNodeFirstChild(tree, container);
        if (box.x > 300 && first == kPrLayoutNodeNone) {
            prLayoutNodeCreateElement(tree, container, s.f->style(block(50)));
            prLayoutNodeCreateText(tree, container, "wide");
        } else if (box.x <= 300) {
            while (first != kPrLayoutNodeNone) {
                prLayoutTreeErase(tree, first);
                first = prLayoutNodeFirstChild(tree, container);
            }
        }
    };
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode queried = f.element(root, queryBox(PrLayoutContainerType_InlineSize));
    f.layout(px(400, 300));
    CHECK(prLayoutNodeFirstChild(f.tree, queried) != kPrLayoutNodeNone);
    float wide = heightOf(f, queried);
    CHECK(wide > 50);
    f.layout(px(200, 300));
    CHECK(prLayoutNodeFirstChild(f.tree, queried) == kPrLayoutNodeNone);
    CHECK(heightOf(f, queried) == 0);
    f.layout(px(400, 300));
    CHECK(heightOf(f, queried) == wide);
    CHECK(verified(f.tree));
}

TEST_CASE("the content of containers in each kind of layout ends styled for the boxes that the layout gives them") {
    StyledFixture t;
    Fixture& f = t.f;
    t.s.rule = stepped;
    prLayoutTreeSetScrollbarKind(f.tree, PrLayoutScrollbarKind_Room);
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    Array<PrLayoutNode> containers;

    // Flex items, which a row grows and a column measures.
    PrLayoutBoxStyle row = block();
    row.display = PrLayoutDisplay_Flex;
    PrLayoutNode flexRow = f.element(root, row);
    PrLayoutFlexStyle grows = prLayoutFlexStyleDefault();
    grows.grow = 1;
    containers.push(queriedIn(f, flexRow, block(), &grows));
    PrLayoutFlexStyle twice = grows;
    twice.grow = 2;
    containers.push(queriedIn(f, flexRow, block(), &twice));
    PrLayoutBoxStyle column = row;
    PrLayoutFlexStyle columnFlex = prLayoutFlexStyleDefault();
    columnFlex.direction = PrLayoutFlexDirection_Column;
    columnFlex.alignItems = PrLayoutAlignment_FlexStart;
    column.height = prLayoutLengthPx(80);
    PrLayoutNode flexColumn = f.element(root, column, nullptr, nullptr, nullptr, &columnFlex);
    PrLayoutBoxStyle half = block();
    half.width = prLayoutLengthPercent(50);
    PrLayoutFlexStyle shrinks = prLayoutFlexStyleDefault();
    containers.push(queriedIn(f, flexColumn, half, &shrinks));

    // A float, an inline-block on a line, and a scroll container.
    PrLayoutBoxStyle floated = block();
    floated.floating = PrLayoutFloat_Left;
    floated.width = prLayoutLengthPercent(30);
    containers.push(queriedIn(f, root, floated));
    PrLayoutNode line = f.element(root, block());
    f.text(line, "before ");
    PrLayoutBoxStyle atomic = block();
    atomic.display = PrLayoutDisplay_InlineBlock;
    atomic.width = prLayoutLengthPercent(40);
    containers.push(queriedIn(f, line, atomic));
    f.text(line, " after");
    PrLayoutBoxStyle scrolls = block();
    scrolls.overflowY = PrLayoutOverflow_Auto;
    scrolls.overflowX = PrLayoutOverflow_Auto;
    scrolls.height = prLayoutLengthPx(30);
    containers.push(queriedIn(f, root, scrolls));

    // A box out of flow, sized by the initial containing block.
    PrLayoutBoxStyle positioned = block();
    positioned.position = PrLayoutPosition_Absolute;
    positioned.width = prLayoutLengthPercent(25);
    containers.push(queriedIn(f, root, positioned));

    // A table cell, which the table measures before it sizes the columns and lays the cell out.
    PrLayoutBoxStyle table = block();
    table.display = PrLayoutDisplay_Table;
    table.width = prLayoutLengthPercent(100);
    PrLayoutNode tableNode = f.element(root, table);
    PrLayoutBoxStyle rowBox = block();
    rowBox.display = PrLayoutDisplay_TableRow;
    PrLayoutNode tableRow = f.element(tableNode, rowBox);
    PrLayoutBoxStyle cell = block();
    cell.display = PrLayoutDisplay_TableCell;
    cell.containInline = 0;
    PrLayoutNode cellNode = f.element(tableRow, cell);
    f.text(cellNode, "cell text");
    containers.push(queriedIn(f, f.element(tableRow, cell), block()));

    // Grid items, in a fixed and flexible column and in an auto column that the grid sizes from its items.
    PrLayoutBoxStyle gridBox = block();
    gridBox.display = PrLayoutDisplay_Grid;
    const PrLayoutGridTrack gridTracks[] = {
        trackPx(60), {prLayoutTrackBreadthAuto(), prLayoutTrackBreadthFlex(1), prLayoutLengthPx(0)},
        {prLayoutTrackBreadthAuto(), prLayoutTrackBreadthAuto(), prLayoutLengthPx(0)},
    };
    PrLayoutGridStyle gridStyle = gridOf(f, gridTracks);
    PrLayoutNode grid = elementWith(f, root, gridBox, &gridStyle);
    containers.push(queriedIn(f, grid, block()));
    containers.push(queriedIn(f, grid, block()));
    PrLayoutNode autoItem = f.element(grid, block());
    f.text(autoItem, "auto column");
    // A container that is a grid and one that is a flex container, whose content the styler adds items to.
    containers.push(queriedIn(f, root, gridBox));
    PrLayoutBoxStyle flexBox = block();
    flexBox.display = PrLayoutDisplay_Flex;
    containers.push(queriedIn(f, root, flexBox));

    // A container that breaks across the columns of a multi-column container.
    PrLayoutFragmentationStyle columns = prLayoutFragmentationStyleDefault();
    columns.columnCount = 3;
    PrLayoutBoxStyle multicol = block();
    multicol.height = prLayoutLengthPx(40);
    PrLayoutNode multi = elementWith(f, root, multicol, nullptr, nullptr, &columns);
    PrLayoutNode broken = queriedIn(f, multi, block());
    f.element(broken, block(60));

    const float widths[] = {400, 250, 600, 120, 400};
    for (float width : widths) {
        CAPTURE(width);
        f.layout(px(width, 300));
        for (PrLayoutNode c : containers) {
            CAPTURE(c);
            // Each container's content is in the styles of the box that the layout gave the container. None of the
            // containers has padding or borders, so its content box is its box less any scrollbar.
            PrLayoutScrollInfo info{};
            float room = prLayoutNodeScrollInfo(f.tree, c, &info) ? prLayoutUnitToPx(info.portExtent.x) : widthOf(f, c);
            CHECK(t.s.stateOf(c).x == room);
            PrLayoutNode first = prLayoutNodeFirstChild(f.tree, c);
            CHECK(heightOf(f, first) == float(int(room / 20)) * 5);
        }
        // The broken container is queried by its content box unbroken, as wide as a column, and its content is laid out
        // in each column.
        PrLayoutRect pieces[4];
        uint32_t count = prLayoutNodeBoxes(f.tree, broken, PrLayoutCoordinates_Viewport, pieces, 4);
        REQUIRE(count >= 2);
        for (uint32_t i = 0; i < count; ++i)
            CHECK(t.s.stateOf(broken).x == prLayoutUnitToPx(pieces[i].right - pieces[i].left));
        CHECK(verified(f.tree));
    }
}

TEST_CASE("a container without the size containment of an axis is styled without that axis") {
    StyledFixture t;
    Fixture& f = t.f;
    // A client's styles that read an axis that the state lacks are unknown, so they read nothing of the box.
    t.s.rule = [](Styler& s, PrLayoutNode container, PrVec2) {
        PrLayoutTree* tree = s.f->tree;
        PrLayoutNode first = prLayoutNodeFirstChild(tree, container);
        while (first != kPrLayoutNodeNone && prLayoutNodeKind(tree, first) != PrLayoutNodeKind_Element)
            first = prLayoutNodeNextSibling(tree, first);
        if (first == kPrLayoutNodeNone)
            return;
        PrLayoutBoxStyle child = block(10);
        child.width = prLayoutLengthPx(s.axesOf(container) == 0 ? 50 : 300);
        prLayoutNodeSetStyle(tree, first, s.f->style(child));
    };
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    // Size containment does not apply to a table or an internal table box, which a client's record of either shows.
    PrLayoutBoxStyle table = queryBox(PrLayoutContainerType_InlineSize);
    table.display = PrLayoutDisplay_Table;
    table.containInline = 0;
    table.width = prLayoutLengthPx(100);
    PrLayoutNode tableNode = f.element(root, table);
    PrLayoutBoxStyle row = block();
    row.display = PrLayoutDisplay_TableRow;
    PrLayoutNode rowNode = f.element(tableNode, row);
    PrLayoutBoxStyle cell = queryBox(PrLayoutContainerType_InlineSize);
    cell.display = PrLayoutDisplay_TableCell;
    cell.containInline = 0;
    PrLayoutNode cellNode = f.element(rowNode, cell);
    PrLayoutNode child = f.element(cellNode, block(10));
    // A size container that a client gives the containment of its inline axis alone is queried in that axis alone.
    PrLayoutBoxStyle inlineOnly = queryBox(PrLayoutContainerType_Size);
    inlineOnly.containBlock = 0;
    PrLayoutNode inlineNode = f.element(root, inlineOnly);
    f.layout(px(400, 300));
    CHECK(t.s.axesOf(tableNode) == 0);
    CHECK(t.s.axesOf(cellNode) == 0);
    CHECK(t.s.axesOf(inlineNode) == PrLayoutQueryAxisFlag_Width);
    CHECK(widthOf(f, child) == 50);
    CHECK(verified(f.tree));
}

TEST_CASE("a layout that keeps no records measures again what a styler's change may have changed") {
    // A verification lays the tree out keeping nothing. A flex item in the scroll container is measured at the same
    // request in each of the container's two states, whose styles differ, and the second measurement is not the first.
    StyledFixture t;
    Fixture& f = t.f;
    prLayoutTreeSetScrollbarKind(f.tree, PrLayoutScrollbarKind_Room);
    t.s.rule = [](Styler& s, PrLayoutNode container, PrVec2 box) {
        PrLayoutTree* tree = s.f->tree;
        PrLayoutNode leaf = prLayoutNodeFirstChild(tree, prLayoutNodeFirstChild(tree, prLayoutNodeFirstChild(tree,
            container)));
        s.setHeight(leaf, box.x > 390 ? 200 : 50);
    };
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scrolls = queryBox(PrLayoutContainerType_InlineSize);
    scrolls.overflowX = PrLayoutOverflow_Auto;
    scrolls.overflowY = PrLayoutOverflow_Auto;
    scrolls.height = prLayoutLengthPx(100);
    PrLayoutNode queried = f.element(root, scrolls);
    PrLayoutBoxStyle column = block();
    column.display = PrLayoutDisplay_Flex;
    column.width = prLayoutLengthPx(50);
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    flex.direction = PrLayoutFlexDirection_Column;
    PrLayoutNode flexNode = f.element(queried, column, nullptr, nullptr, nullptr, &flex);
    PrLayoutNode item = f.element(flexNode, block());
    PrLayoutNode leaf = f.element(item, block(1));
    f.layout(px(400, 300));
    CHECK(t.s.stateOf(queried).x == 400 - kPrLayoutScrollbarWidth);
    CHECK(heightOf(f, leaf) == 50);
    CHECK(heightOf(f, item) == 50);
    CHECK(verified(f.tree));
}

TEST_CASE("a layout whose styler changed the content of its containers leaves nothing to lay out again") {
    StyledFixture t;
    Fixture& f = t.f;
    t.s.rule = halfWidth;
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutNode queried = f.element(root, queryBox(PrLayoutContainerType_InlineSize));
    f.element(queried, block(1));
    f.layout(px(400, 300));
    f.layout(px(400, 300));
    PrLayoutTreeStats stats = prLayoutTreeStats(f.tree);
    CHECK(stats.blocksLaidOut == 0);
}

TEST_CASE("a math box whose content decides its inline size is styled in no axes") {
    StyledFixture t;
    Fixture& f = t.f;
    t.s.rule = [](Styler&, PrLayoutNode, PrVec2) {};
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle box = queryBox(PrLayoutContainerType_InlineSize);
    box.display = PrLayoutDisplay_InlineMath;
    box.containIntrinsicWidth = prLayoutLengthPx(30);
    PrLayoutMathStyle row = prLayoutMathStyleDefault();
    row.kind = PrLayoutMathKind_Row;
    PrLayoutStyle record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
    record.groups[PrLayoutGroup_Math] = prLayoutMathStyleIntern(f.tree, &row);
    PrLayoutNode math = prLayoutNodeCreateElement(f.tree, root, prLayoutStyleIntern(f.tree, &record));
    f.layout(px(400, 300));
    CHECK(widthOf(f, math) == 30);
    CHECK(t.s.axesOf(math) == 0);
    CHECK(verified(f.tree));
}

TEST_CASE("a layout that keeps no records finds again the intrinsic sizes that a styler's change may have changed") {
    // A scroll container lays its content out in two states, without its scrollbar and then with it, and the flex
    // item's max-content size, which sizes it, differs between them.
    StyledFixture t;
    Fixture& f = t.f;
    prLayoutTreeSetScrollbarKind(f.tree, PrLayoutScrollbarKind_Room);
    t.s.rule = [](Styler& s, PrLayoutNode container, PrVec2 box) {
        PrLayoutTree* tree = s.f->tree;
        PrLayoutNode leaf = prLayoutNodeFirstChild(tree, prLayoutNodeFirstChild(tree, prLayoutNodeFirstChild(tree,
            container)));
        float size = box.x > 390 ? 200 : 50;
        PrLayoutBoxStyle sized = block(size);
        sized.width = prLayoutLengthPx(size);
        prLayoutNodeSetStyle(tree, leaf, s.f->style(sized));
    };
    PrLayoutNode root = f.element(kPrLayoutNodeNone, block());
    PrLayoutBoxStyle scrolls = queryBox(PrLayoutContainerType_InlineSize);
    scrolls.overflowX = PrLayoutOverflow_Auto;
    scrolls.overflowY = PrLayoutOverflow_Auto;
    scrolls.height = prLayoutLengthPx(100);
    PrLayoutNode queried = f.element(root, scrolls);
    PrLayoutBoxStyle row = block();
    row.display = PrLayoutDisplay_Flex;
    PrLayoutNode flexNode = f.element(queried, row);
    PrLayoutNode item = f.element(flexNode, block());
    f.element(item, block(1));
    f.layout(px(400, 300));
    CHECK(t.s.stateOf(queried).x == 400 - kPrLayoutScrollbarWidth);
    CHECK(widthOf(f, item) == 50);
    CHECK(verified(f.tree));
}
