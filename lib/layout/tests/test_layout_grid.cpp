// Grid layout: a grid container's items, placed in its grid and sized with its tracks, and what each layout of them
// costs. Words are inline-blocks 20px tall of the widths given, in a font of size 0, with no white space between them,
// so that lines break between any two and are only as tall as their words.

#include "pr/layout_query.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/span.h"

#include "layout/tests/layout_fixture.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// A track of a fixed size, a flex factor, an intrinsic size, a range, or fit-content.
PrLayoutGridTrack fixed(float px) {
    return PrLayoutGridTrack{prLayoutTrackBreadthPx(px), prLayoutTrackBreadthPx(px), prLayoutLengthPx(0)};
}
PrLayoutGridTrack percent(float value) {
    return PrLayoutGridTrack{
        prLayoutTrackBreadthPercent(value), prLayoutTrackBreadthPercent(value),
        prLayoutLengthPx(0),
    };
}
PrLayoutGridTrack fr(float factor) {
    return PrLayoutGridTrack{prLayoutTrackBreadthAuto(), prLayoutTrackBreadthFlex(factor), prLayoutLengthPx(0)};
}
PrLayoutGridTrack autoTrack() {
    return PrLayoutGridTrack{prLayoutTrackBreadthAuto(), prLayoutTrackBreadthAuto(), prLayoutLengthPx(0)};
}
PrLayoutGridTrack minContent() {
    return PrLayoutGridTrack{prLayoutTrackBreadthMinContent(), prLayoutTrackBreadthMinContent(), prLayoutLengthPx(0)};
}
PrLayoutGridTrack maxContent() {
    return PrLayoutGridTrack{prLayoutTrackBreadthMaxContent(), prLayoutTrackBreadthMaxContent(), prLayoutLengthPx(0)};
}
PrLayoutGridTrack minmax(PrLayoutTrackBreadth min, PrLayoutTrackBreadth max) {
    return PrLayoutGridTrack{min, max, prLayoutLengthPx(0)};
}
PrLayoutGridTrack fitContent(float px) {
    return PrLayoutGridTrack{prLayoutTrackBreadthAuto(), prLayoutTrackBreadthFitContent(), prLayoutLengthPx(px)};
}

// A grid-placement value: a line, a span, or auto.
PrLayoutGridLine line(int16_t integer, PrLayoutName name = kPrLayoutNameNone) {
    return PrLayoutGridLine{name, integer, PrLayoutGridLineKind_Line, 0};
}
PrLayoutGridLine span(int16_t integer, PrLayoutName name = kPrLayoutNameNone) {
    return PrLayoutGridLine{name, integer, PrLayoutGridLineKind_Span, 0};
}

// A tree whose root is in a font of size 0, with helpers for the boxes, words and grid groups that grid cases are made
// of.
struct Stage {
    Fixture f;
    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    PrLayoutNode root = kPrLayoutNodeNone;

    Stage() {
        font.font = textFontOf(0);
        root = add(kPrLayoutNodeNone, block());
    }

    // Returns the record of a box with its grid and flex groups.
    uint32_t style(const PrLayoutBoxStyle& box, const PrLayoutGridStyle& grid = prLayoutGridStyleDefault(),
            const PrLayoutFlexStyle& flex = prLayoutFlexStyleDefault()) {
        PrLayoutStyle record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
        record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(f.tree, &font);
        record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(f.tree, &flex);
        record.groups[PrLayoutGroup_Grid] = prLayoutGridStyleIntern(f.tree, &grid);
        return prLayoutStyleIntern(f.tree, &record);
    }

    // Creates an element under `parent`.
    PrLayoutNode add(PrLayoutNode parent, const PrLayoutBoxStyle& box,
            const PrLayoutGridStyle& grid = prLayoutGridStyleDefault(),
            const PrLayoutFlexStyle& flex = prLayoutFlexStyleDefault()) {
        PrLayoutNode node = prLayoutNodeCreateElement(f.tree, parent, style(box, grid, flex));
        if (parent == kPrLayoutNodeNone)
            f.root = node;
        return node;
    }

    // Interns a track list of `tracks`, with the names given, by line.
    PrLayoutGridTracksIndex tracks(Span<const PrLayoutGridTrack> list, Span<const PrLayoutGridLineName> names = {}) {
        PrLayoutGridTrackList desc{
            .tracks = list.data(),
            .trackCount = list.count(),
            .names = names.data(),
            .nameCount = names.count(),
        };
        return prLayoutGridTracksIntern(f.tree, &desc);
    }
    // Interns a track list of the one track `only`.
    PrLayoutGridTracksIndex track(const PrLayoutGridTrack& only) {
        return tracks(Span<const PrLayoutGridTrack>(&only, 1));
    }

    // Interns a track list whose tracks from `start`, `count` of them, repeat automatically by `repeat`.
    PrLayoutGridTracksIndex repeating(Span<const PrLayoutGridTrack> list, uint32_t start, uint32_t count,
            PrLayoutGridRepeat repeat) {
        PrLayoutGridTrackList desc{
            .tracks = list.data(),
            .trackCount = list.count(),
            .repeat = repeat,
            .repeatStart = start,
            .repeatCount = count,
        };
        return prLayoutGridTracksIntern(f.tree, &desc);
    }

    // Interns a subgrid's <line-name-list> that covers `lines` lines and gives them `names`.
    PrLayoutGridTracksIndex subgrid(Span<const PrLayoutGridLineName> names = {}, uint32_t lines = 0) {
        PrLayoutGridTrackList desc{
            .names = names.data(),
            .nameCount = names.count(),
            .subgrid = true,
            .lineCount = lines,
        };
        return prLayoutGridTracksIntern(f.tree, &desc);
    }

    // Creates a grid container under `parent` that is a subgrid along its columns, placed by `placement`, with padding
    // of `padding` on each side. Its columns' template is `list`, or a subgrid that names no lines if none is given.
    PrLayoutNode subgrid(PrLayoutNode parent, PrLayoutGridStyle placement, float padding = 0,
            const PrLayoutFlexStyle& flex = prLayoutFlexStyleDefault(),
            PrLayoutGridTracksIndex list = kPrLayoutGridTracksNone) {
        placement.templateColumns = list != kPrLayoutGridTracksNone ? list : subgrid();
        PrLayoutBoxStyle box = block();
        box.display = PrLayoutDisplay_Grid;
        for (PrLayoutLength& side : box.padding)
            side = prLayoutLengthPx(padding);
        return add(parent, box, placement, flex);
    }

    PrLayoutName name(const char* text) { return prLayoutNameIntern(f.tree, text); }

    // Creates a grid container under `parent`, `width` wide if given.
    PrLayoutNode grid(PrLayoutNode parent, const PrLayoutGridStyle& grid, float width = -1,
            const PrLayoutFlexStyle& flex = prLayoutFlexStyleDefault()) {
        PrLayoutBoxStyle box = block();
        box.display = PrLayoutDisplay_Grid;
        if (width >= 0)
            box.width = prLayoutLengthPx(width);
        return add(parent, box, grid, flex);
    }

    // Creates an item under `parent`, placed by `placement`, `width` by `height` if given.
    PrLayoutNode item(PrLayoutNode parent, const PrLayoutGridStyle& placement = prLayoutGridStyleDefault(),
            float width = -1, float height = -1, const PrLayoutFlexStyle& flex = prLayoutFlexStyleDefault()) {
        PrLayoutBoxStyle box = block();
        if (width >= 0)
            box.width = prLayoutLengthPx(width);
        if (height >= 0)
            box.height = prLayoutLengthPx(height);
        return add(parent, box, placement, flex);
    }

    // Creates a word `width` wide and 20px tall.
    void word(PrLayoutNode parent, float width) {
        PrLayoutBoxStyle box = block(20);
        box.display = PrLayoutDisplay_InlineBlock;
        box.width = prLayoutLengthPx(width);
        add(parent, box);
    }

    // Creates words of the widths given, each 20px tall.
    void words(PrLayoutNode parent, Span<const float> widths) {
        for (float width : widths)
            word(parent, width);
    }

    void layout(float width = 600, float height = 400) {
        f.layout(px(width, height));
        CHECK(verified(f.tree));
    }

    PrLayoutTreeStats stats() { return prLayoutTreeStats(f.tree); }

    PrRect at(PrLayoutNode node) { return f.bounds(node); }
    float left(PrLayoutNode node) { return at(node).left; }
    float top(PrLayoutNode node) { return at(node).top; }
    float width(PrLayoutNode node) { return at(node).right - at(node).left; }
    float height(PrLayoutNode node) { return at(node).bottom - at(node).top; }
};

// Returns a placement in both axes: rows `rowStart` to `rowEnd`, and columns `columnStart` to `columnEnd`.
PrLayoutGridStyle area(PrLayoutGridLine rowStart, PrLayoutGridLine columnStart, PrLayoutGridLine rowEnd,
        PrLayoutGridLine columnEnd) {
    PrLayoutGridStyle grid = prLayoutGridStyleDefault();
    grid.rowStart = rowStart;
    grid.columnStart = columnStart;
    grid.rowEnd = rowEnd;
    grid.columnEnd = columnEnd;
    return grid;
}

// Returns a placement in the columns alone.
PrLayoutGridStyle columns(PrLayoutGridLine start, PrLayoutGridLine end = PrLayoutGridLine{}) {
    PrLayoutGridStyle grid = prLayoutGridStyleDefault();
    grid.columnStart = start;
    grid.columnEnd = end;
    return grid;
}

// Returns a placement in the rows alone.
PrLayoutGridStyle rows(PrLayoutGridLine start, PrLayoutGridLine end = PrLayoutGridLine{}) {
    PrLayoutGridStyle grid = prLayoutGridStyleDefault();
    grid.rowStart = start;
    grid.rowEnd = end;
    return grid;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("grid items fill a fixed grid in rows, in document order") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {fixed(100), fixed(200)};
    style.templateColumns = s.tracks(columnTracks);
    const PrLayoutGridTrack rowTracks[] = {fixed(50), fixed(60)};
    style.templateRows = s.tracks(rowTracks);
    PrLayoutNode g = s.grid(s.root, style);
    PrLayoutNode a = s.item(g);
    PrLayoutNode b = s.item(g);
    PrLayoutNode c = s.item(g);
    PrLayoutNode d = s.item(g);
    s.layout();
    checkRect(s.at(a), 0, 0, 100, 50);
    checkRect(s.at(b), 100, 0, 300, 50);
    checkRect(s.at(c), 0, 50, 100, 110);
    checkRect(s.at(d), 100, 50, 300, 110);
    // The container's auto height is its rows', and its width fills its containing block.
    checkRect(s.at(g), 0, 0, 600, 110);
    CHECK(s.stats().gridsLaidOut == 1);
}

TEST_CASE("flexible columns share the free space by their factors, and gaps come out first") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {fr(1), fr(2), fixed(40)};
    style.templateColumns = s.tracks(columnTracks);
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    flex.columnGap = prLayoutLengthPx(10);
    PrLayoutNode g = s.grid(s.root, style, 360, flex);
    PrLayoutNode a = s.item(g, prLayoutGridStyleDefault(), -1, 20);
    PrLayoutNode b = s.item(g, prLayoutGridStyleDefault(), -1, 20);
    PrLayoutNode c = s.item(g, prLayoutGridStyleDefault(), -1, 20);
    s.layout();
    // 360 less the 40px track and two 10px gaps leaves 300, split 1:2.
    checkRect(s.at(a), 0, 0, 100, 20);
    checkRect(s.at(b), 110, 0, 310, 20);
    checkRect(s.at(c), 320, 0, 360, 20);
}

TEST_CASE("auto tracks fit their items' content and stretch over the free space") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {autoTrack(), autoTrack()};
    style.templateColumns = s.tracks(columnTracks);
    PrLayoutNode g = s.grid(s.root, style, 300);
    PrLayoutNode a = s.item(g);
    const float aWords[] = {30, 20};
    s.words(a, aWords);
    PrLayoutNode b = s.item(g);
    s.word(b, 50);
    s.layout();
    // The tracks take their items' max-content sizes, 50 each, and share the 200px left equally.
    CHECK(s.width(a) == doctest::Approx(150));
    CHECK(s.left(b) == doctest::Approx(150));
    CHECK(s.width(b) == doctest::Approx(150));
    CHECK(s.height(a) == doctest::Approx(20));
}

TEST_CASE("content-sized tracks that do not stretch keep their content's sizes") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {minContent(), maxContent(), fitContent(40)};
    style.templateColumns = s.tracks(columnTracks);
    PrLayoutNode g = s.grid(s.root, style, 400);
    PrLayoutNode a = s.item(g);
    const float aWords[] = {30, 20};
    s.words(a, aWords);
    PrLayoutNode b = s.item(g);
    const float bWords[] = {30, 20};
    s.words(b, bWords);
    PrLayoutNode c = s.item(g);
    const float cWords[] = {30, 20};
    s.words(c, cWords);
    s.layout();
    CHECK(s.width(a) == doctest::Approx(30));
    CHECK(s.height(a) == doctest::Approx(40));
    CHECK(s.width(b) == doctest::Approx(50));
    CHECK(s.width(c) == doctest::Approx(40));
    CHECK(s.left(c) == doctest::Approx(80));
}

TEST_CASE("an item spanning auto tracks grows the tracks that its content needs") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {
        minmax(prLayoutTrackBreadthMinContent(), prLayoutTrackBreadthMaxContent()),
        minmax(prLayoutTrackBreadthMinContent(), prLayoutTrackBreadthMaxContent()),
    };
    style.templateColumns = s.tracks(columnTracks);
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    flex.justifyContent = PrLayoutAlignment_Start;
    PrLayoutNode g = s.grid(s.root, style, 400, flex);
    // The note's example (css-grid-1/#algo-spanning-items): an item of 10 in the first track, and one spanning both
    // whose min-content is 30 and max-content 100.
    PrLayoutNode first = s.item(g);
    s.word(first, 10);
    PrLayoutNode spanning = s.item(g, area(line(2), line(1), PrLayoutGridLine{}, span(2)));
    const float spanningWords[] = {30, 30, 40};
    s.words(spanning, spanningWords);
    s.layout();
    // The first track stays at its item's size, and the second takes the rest of the spanning item's needs.
    CHECK(s.width(first) == doctest::Approx(10));
    CHECK(s.width(spanning) == doctest::Approx(100));
}

TEST_CASE("items spanning auto tracks may each be a grid whose own spanning items size it as they contribute") {
    // Each outer item's contribution sizes its own grid in the same scratch memory, with more spanning items than the
    // outer grid has, so the outer grid's list of them grows under it.
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {
        minmax(prLayoutTrackBreadthMinContent(), prLayoutTrackBreadthMaxContent()),
        minmax(prLayoutTrackBreadthMinContent(), prLayoutTrackBreadthMaxContent()),
    };
    style.templateColumns = s.tracks(columnTracks);
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    flex.justifyContent = PrLayoutAlignment_Start;
    PrLayoutNode g = s.grid(s.root, style, 400, flex);
    PrLayoutNode inner[2];
    for (uint32_t k = 0; k < 2; ++k) {
        PrLayoutGridStyle innerStyle = area(PrLayoutGridLine{}, line(1), PrLayoutGridLine{}, span(2));
        innerStyle.templateColumns = s.tracks(columnTracks);
        inner[k] = s.grid(g, innerStyle, -1, flex);
        for (uint32_t i = 0; i < 300; ++i)
            s.word(s.item(inner[k], area(PrLayoutGridLine{}, line(1), PrLayoutGridLine{}, span(2))), 20 + 10 * float(k));
    }
    s.layout();
    // Each grid's content is the widest of its spanning items, 20 and 30. The outer tracks hold the wider grid, and
    // both grids stretch to the tracks that they share, so the narrower one is 30 wide too.
    CHECK(s.width(inner[0]) == doctest::Approx(30));
    CHECK(s.width(inner[1]) == doctest::Approx(30));
}

TEST_CASE("spanning items that are grids of spanning items size their tracks with their own") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack list[] = {autoTrack(), autoTrack()};
    style.templateColumns = s.tracks(list);
    PrLayoutNode g = s.grid(s.root, style, 400);
    // Each spanning item is a grid of more spanning items than the outer grid has, which its contribution sizes while
    // the outer grid is still going through its own.
    PrLayoutGridStyle spanning = style;
    spanning.columnStart = line(1);
    spanning.columnEnd = span(2);
    PrLayoutNode inner[2];
    for (PrLayoutNode& n : inner) {
        n = s.grid(g, spanning);
        for (uint32_t k = 0; k < 64; ++k)
            s.word(s.item(n, columns(line(1), span(2))), 30);
    }
    s.layout();
    for (PrLayoutNode n : inner)
        CHECK(s.width(n) == doctest::Approx(400));
}

TEST_CASE("line placement counts from the end with negative lines and creates implicit tracks") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {fixed(100), fixed(100), fixed(100)};
    style.templateColumns = s.tracks(columnTracks);
    style.autoColumns = s.track(fixed(30));
    style.autoRows = s.track(fixed(25));
    PrLayoutNode g = s.grid(s.root, style);
    PrLayoutNode last = s.item(g, columns(line(-2), line(-1)));
    PrLayoutNode before = s.item(g, columns(line(-6), span(1)));
    PrLayoutNode after = s.item(g, columns(line(4)));
    s.layout();
    // Line -6 is two implicit lines before the explicit grid, which then starts 60px in.
    CHECK(s.left(before) == doctest::Approx(0));
    CHECK(s.width(before) == doctest::Approx(30));
    CHECK(s.left(last) == doctest::Approx(260));
    CHECK(s.width(last) == doctest::Approx(100));
    // Line 4 is the explicit grid's last line, so an item that starts there is in an implicit column past it.
    CHECK(s.left(after) == doctest::Approx(360));
    CHECK(s.width(after) == doctest::Approx(30));
    CHECK(s.height(after) == doctest::Approx(25));
}

TEST_CASE("conflicting placements swap, collapse to one track, or drop the end's span") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {fixed(10), fixed(20), fixed(30), fixed(40)};
    style.templateColumns = s.tracks(columnTracks);
    const PrLayoutGridTrack rowTracks[] = {fixed(10), fixed(10), fixed(10)};
    style.templateRows = s.tracks(rowTracks);
    PrLayoutNode g = s.grid(s.root, style);
    PrLayoutNode swapped = s.item(g, area(line(1), line(4), PrLayoutGridLine{}, line(2)));
    PrLayoutNode same = s.item(g, area(line(2), line(3), PrLayoutGridLine{}, line(3)));
    PrLayoutNode spans = s.item(g, area(line(3), span(2), PrLayoutGridLine{}, span(3)));
    s.layout();
    CHECK(s.left(swapped) == doctest::Approx(10));
    CHECK(s.width(swapped) == doctest::Approx(50));
    CHECK(s.left(same) == doctest::Approx(30));
    CHECK(s.width(same) == doctest::Approx(30));
    // Two spans keep the start's, and the item is placed automatically in its row.
    CHECK(s.left(spans) == doctest::Approx(0));
    CHECK(s.width(spans) == doctest::Approx(30));
}

TEST_CASE("named lines and areas place items, and a name alone finds an area's edges") {
    Stage s;
    PrLayoutName header = s.name("header");
    PrLayoutName main = s.name("main");
    PrLayoutName side = s.name("side");
    PrLayoutName content = s.name("content");
    PrLayoutGridArea areas[] = {{header, 0, 1, 0, 2}, {side, 1, 2, 0, 1}, {main, 1, 2, 1, 2}};
    PrLayoutGridAreas template_{.rowCount = 2, .columnCount = 2, .areas = areas, .areaCount = 3};
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    style.templateAreas = prLayoutGridAreasIntern(s.f.tree, &template_);
    const PrLayoutGridTrack columnTracks[] = {fixed(100), fixed(300)};
    const PrLayoutGridLineName columnNames[] = {{1, content}, {2, content}};
    style.templateColumns = s.tracks(columnTracks, columnNames);
    const PrLayoutGridTrack rowTracks[] = {fixed(40), fixed(200)};
    style.templateRows = s.tracks(rowTracks);
    PrLayoutNode g = s.grid(s.root, style);
    PrLayoutNode m = s.item(g, area(line(0, main), line(0, main), line(0, main), line(0, main)));
    PrLayoutNode h = s.item(g, area(line(0, header), line(0, header), line(0, header), line(0, header)));
    PrLayoutNode c = s.item(g, area(line(2), line(1, content), PrLayoutGridLine{}, line(2, content)));
    s.layout();
    checkRect(s.at(h), 0, 0, 400, 40);
    checkRect(s.at(m), 100, 40, 400, 240);
    checkRect(s.at(c), 100, 40, 400, 240);
}

TEST_CASE("auto-placement fills rows past placed items, or holes too if dense") {
    const bool denses[] = {false, true};
    for (bool dense : denses) {
        Stage s;
        PrLayoutGridStyle style = prLayoutGridStyleDefault();
        const PrLayoutGridTrack columnTracks[] = {fixed(10), fixed(10), fixed(10)};
        style.templateColumns = s.tracks(columnTracks);
        style.autoRows = s.track(fixed(10));
        style.autoFlow = dense ? PrLayoutGridAutoFlowFlag_Dense : 0;
        PrLayoutNode g = s.grid(s.root, style);
        PrLayoutNode a = s.item(g);
        PrLayoutNode wide = s.item(g, columns(span(3)));
        PrLayoutNode b = s.item(g);
        s.layout();
        CHECK(s.top(a) == doctest::Approx(0));
        CHECK(s.top(wide) == doctest::Approx(10));
        // A sparse flow goes on past the wide item, and a dense one fills the first row's hole.
        CHECK(s.top(b) == doctest::Approx(dense ? 0 : 20));
        CHECK(s.left(b) == doctest::Approx(dense ? 10 : 0));
    }
}

TEST_CASE("a column flow fills each column in turn") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack rowTracks[] = {fixed(10), fixed(10)};
    style.templateRows = s.tracks(rowTracks);
    style.autoColumns = s.track(fixed(15));
    style.autoFlow = PrLayoutGridAutoFlowFlag_Column;
    PrLayoutNode g = s.grid(s.root, style);
    PrLayoutNode a = s.item(g);
    PrLayoutNode b = s.item(g);
    PrLayoutNode c = s.item(g);
    s.layout();
    checkRect(s.at(a), 0, 0, 15, 10);
    checkRect(s.at(b), 0, 10, 15, 20);
    checkRect(s.at(c), 15, 0, 30, 10);
}

TEST_CASE("order changes where items are placed automatically and the order they paint in") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {fixed(10), fixed(10)};
    style.templateColumns = s.tracks(columnTracks);
    PrLayoutNode g = s.grid(s.root, style);
    PrLayoutFlexStyle later = prLayoutFlexStyleDefault();
    later.order = 1;
    PrLayoutNode a = s.item(g, prLayoutGridStyleDefault(), -1, 10, later);
    PrLayoutNode b = s.item(g, prLayoutGridStyleDefault(), -1, 10);
    s.layout();
    CHECK(s.left(b) == doctest::Approx(0));
    CHECK(s.left(a) == doctest::Approx(10));
}

TEST_CASE("auto-fill repeats as many tracks as fit, and auto-fit collapses the empty ones") {
    const PrLayoutGridRepeat repeats[] = {PrLayoutGridRepeat_AutoFill, PrLayoutGridRepeat_AutoFit};
    for (PrLayoutGridRepeat repeat : repeats) {
        Stage s;
        PrLayoutGridStyle style = prLayoutGridStyleDefault();
        const PrLayoutGridTrack repeated[] = {minmax(prLayoutTrackBreadthPx(100), prLayoutTrackBreadthFlex(1))};
        style.templateColumns = s.repeating(repeated, 0, 1, repeat);
        PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
        flex.columnGap = prLayoutLengthPx(10);
        PrLayoutNode g = s.grid(s.root, style, 450, flex);
        PrLayoutNode a = s.item(g, prLayoutGridStyleDefault(), -1, 10);
        PrLayoutNode b = s.item(g, prLayoutGridStyleDefault(), -1, 10);
        s.layout();
        if (repeat == PrLayoutGridRepeat_AutoFill) {
            // Four 100px tracks and three gaps fit in 450: the tracks share the 20px left.
            CHECK(s.width(a) == doctest::Approx(105));
            CHECK(s.left(b) == doctest::Approx(115));
        } else {
            // The two empty tracks collapse with their gaps, and the two left share what remains.
            CHECK(s.width(a) == doctest::Approx(220));
            CHECK(s.left(b) == doctest::Approx(230));
        }
    }
}

TEST_CASE("items align in their areas, and auto margins take the free space first") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {fixed(100), fixed(100)};
    style.templateColumns = s.tracks(columnTracks);
    style.templateRows = s.track(fixed(100));
    PrLayoutNode g = s.grid(s.root, style);
    PrLayoutFlexStyle centered = prLayoutFlexStyleDefault();
    centered.justifySelf = PrLayoutAlignment_Center;
    centered.alignSelf = PrLayoutAlignment_End;
    PrLayoutNode a = s.item(g, prLayoutGridStyleDefault(), 20, 10, centered);
    PrLayoutBoxStyle box = block(10);
    box.width = prLayoutLengthPx(20);
    box.margin[PrRectSide_Left] = prLayoutLengthAuto();
    PrLayoutNode b = s.add(g, box);
    PrLayoutNode stretched = s.add(s.root, block());
    (void)stretched;
    s.layout();
    checkRect(s.at(a), 40, 90, 60, 100);
    checkRect(s.at(b), 180, 0, 200, 10);
}

TEST_CASE("items stretch over their areas unless they have a size, and fit their content otherwise") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    style.templateColumns = s.track(fixed(100));
    const PrLayoutGridTrack rowTracks[] = {fixed(60), fixed(60)};
    style.templateRows = s.tracks(rowTracks);
    PrLayoutNode g = s.grid(s.root, style);
    PrLayoutNode stretched = s.item(g);
    s.word(stretched, 30);
    PrLayoutFlexStyle start = prLayoutFlexStyleDefault();
    start.justifySelf = PrLayoutAlignment_Start;
    start.alignSelf = PrLayoutAlignment_Start;
    PrLayoutNode fitted = s.item(g, prLayoutGridStyleDefault(), -1, -1, start);
    s.word(fitted, 30);
    s.layout();
    checkRect(s.at(stretched), 0, 0, 100, 60);
    checkRect(s.at(fitted), 0, 60, 30, 80);
}

TEST_CASE("justify-content and align-content place the tracks in the content box") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {fixed(100), fixed(100)};
    style.templateColumns = s.tracks(columnTracks);
    style.templateRows = s.track(fixed(50));
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    flex.justifyContent = PrLayoutAlignment_SpaceBetween;
    flex.alignContent = PrLayoutAlignment_Center;
    PrLayoutBoxStyle box = block(150);
    box.display = PrLayoutDisplay_Grid;
    box.width = prLayoutLengthPx(400);
    PrLayoutNode g = s.add(s.root, box, style, flex);
    PrLayoutNode a = s.item(g);
    PrLayoutNode b = s.item(g);
    s.layout();
    checkRect(s.at(a), 0, 50, 100, 100);
    checkRect(s.at(b), 300, 50, 400, 100);
}

TEST_CASE("percentage rows of an auto height resolve against the height that their content gives") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack rowTracks[] = {autoTrack(), percent(50)};
    style.templateRows = s.tracks(rowTracks);
    PrLayoutNode g = s.grid(s.root, style, 100);
    PrLayoutNode a = s.item(g, prLayoutGridStyleDefault(), -1, 80);
    PrLayoutNode b = s.item(g);
    s.layout();
    // The rows are 80 and auto while the height is found, and then the second is half of that height.
    CHECK(s.height(g) == doctest::Approx(80));
    CHECK(s.height(a) == doctest::Approx(80));
    CHECK(s.top(b) == doctest::Approx(80));
    CHECK(s.height(b) == doctest::Approx(40));
}

TEST_CASE("an inline grid shrinks to its columns' content") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {autoTrack(), fixed(40)};
    style.templateColumns = s.tracks(columnTracks);
    PrLayoutBoxStyle box = block();
    box.display = PrLayoutDisplay_InlineGrid;
    PrLayoutNode g = s.add(s.root, box, style);
    PrLayoutNode a = s.item(g);
    const float aWords[] = {30, 20};
    s.words(a, aWords);
    s.item(g, prLayoutGridStyleDefault(), -1, 10);
    s.layout();
    CHECK(s.width(g) == doctest::Approx(90));
    CHECK(s.width(a) == doctest::Approx(50));
}

TEST_CASE("a positioned grid places a box out of flow in the area its placement names") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {fixed(100), fixed(100), fixed(100)};
    style.templateColumns = s.tracks(columnTracks);
    const PrLayoutGridTrack rowTracks[] = {fixed(50), fixed(50)};
    style.templateRows = s.tracks(rowTracks);
    PrLayoutBoxStyle box = block();
    box.display = PrLayoutDisplay_Grid;
    box.position = PrLayoutPosition_Relative;
    box.padding[PrRectSide_Left] = prLayoutLengthPx(10);
    box.width = prLayoutLengthPx(400);
    PrLayoutNode g = s.add(s.root, box, style);
    PrLayoutBoxStyle abs = block();
    abs.position = PrLayoutPosition_Absolute;
    for (uint32_t side = 0; side < PrRectSide_Count; ++side)
        abs.inset[side] = prLayoutLengthPx(0);
    PrLayoutNode placed = s.add(g, abs, area(line(2), line(2), PrLayoutGridLine{}, span(2)));
    // An auto line is the padding edge: this box runs from the padding box's left to the end of the first column, and
    // from the first row line to the padding box's bottom.
    PrLayoutNode padded = s.add(g, abs, area(line(1), PrLayoutGridLine{}, PrLayoutGridLine{}, line(2)));
    s.layout();
    checkRect(s.at(placed), 110, 50, 310, 100);
    checkRect(s.at(padded), 0, 0, 110, 100);
}

TEST_CASE("a child out of flow has its static position as the sole item of the content box") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    style.templateColumns = s.track(fixed(100));
    PrLayoutBoxStyle box = block(100);
    box.display = PrLayoutDisplay_Grid;
    box.width = prLayoutLengthPx(200);
    PrLayoutNode g = s.add(s.root, box, style);
    PrLayoutBoxStyle abs = block(10);
    abs.width = prLayoutLengthPx(20);
    abs.position = PrLayoutPosition_Absolute;
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    flex.justifySelf = PrLayoutAlignment_End;
    flex.alignSelf = PrLayoutAlignment_Center;
    PrLayoutNode child = s.add(g, abs, prLayoutGridStyleDefault(), flex);
    s.layout();
    checkRect(s.at(child), 180, 45, 200, 55);
}

TEST_CASE("items aligned by baseline share their row's baseline, which the row grows to fit") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {fixed(100), fixed(100)};
    style.templateColumns = s.tracks(columnTracks);
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    flex.alignItems = PrLayoutAlignment_Baseline;
    PrLayoutNode g = s.grid(s.root, style, -1, flex);
    // Two items whose single lines of words end 20px down, one pushed down by 30px of padding.
    PrLayoutNode a = s.item(g);
    s.word(a, 20);
    PrLayoutBoxStyle padded = block();
    padded.padding[PrRectSide_Top] = prLayoutLengthPx(30);
    PrLayoutNode b = s.add(g, padded);
    s.word(b, 20);
    s.layout();
    CHECK(s.top(a) == doctest::Approx(30));
    CHECK(s.top(b) == doctest::Approx(0));
    CHECK(s.height(g) == doctest::Approx(50));
}

TEST_CASE("a change to an item's placement lays out its container, and the item only if its area changes") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {fixed(100), fixed(100)};
    style.templateColumns = s.tracks(columnTracks);
    PrLayoutNode g = s.grid(s.root, style);
    PrLayoutNode a = s.item(g, prLayoutGridStyleDefault(), -1, 10);
    PrLayoutNode b = s.item(g, prLayoutGridStyleDefault(), -1, 10);
    s.layout();
    CHECK(s.left(b) == doctest::Approx(100));
    PrLayoutBoxStyle box = block(10);
    prLayoutNodeSetStyle(s.f.tree, b, s.style(box, rows(line(2))));
    s.layout();
    CHECK(s.left(b) == doctest::Approx(0));
    CHECK(s.top(b) == doctest::Approx(10));
    CHECK(s.left(a) == doctest::Approx(0));
    CHECK(s.stats().gridsLaidOut == 1);
    // The items' areas are the same size, so neither is laid out again.
    CHECK(s.stats().blocksLaidOut <= 2);
}

TEST_CASE("a grid lays out nothing again when nothing changed") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {autoTrack(), fr(1)};
    style.templateColumns = s.tracks(columnTracks);
    PrLayoutNode g = s.grid(s.root, style);
    PrLayoutNode a = s.item(g);
    const float aWords[] = {30, 20};
    s.words(a, aWords);
    s.item(g);
    s.layout();
    s.layout();
    CHECK(s.stats().gridsLaidOut == 0);
    CHECK(s.stats().blocksLaidOut == 0);
}

TEST_CASE("text in a grid container is an anonymous item, which contributes its content's sizes") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {maxContent(), fixed(100)};
    style.templateColumns = s.tracks(columnTracks);
    PrLayoutNode g = s.grid(s.root, style);
    s.f.text(g, "x");
    PrLayoutNode b = s.item(g, prLayoutGridStyleDefault(), -1, 10);
    s.layout();
    // The text is set in a font of size 0, so its column is empty.
    CHECK(s.left(b) == doctest::Approx(0));
    CHECK(s.width(b) == doctest::Approx(100));
}

TEST_CASE("a grid that is measured is solved alone, without its items' final layouts") {
    Stage s;
    PrLayoutBoxStyle row = block();
    row.display = PrLayoutDisplay_Flex;
    row.width = prLayoutLengthPx(300);
    PrLayoutNode r = s.add(s.root, row);
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {fixed(50), fixed(50)};
    style.templateColumns = s.tracks(columnTracks);
    PrLayoutBoxStyle box = block();
    box.display = PrLayoutDisplay_Grid;
    PrLayoutNode g = s.add(r, box, style);
    PrLayoutNode a = s.item(g, prLayoutGridStyleDefault(), -1, 30);
    s.item(g, prLayoutGridStyleDefault(), -1, 40);
    s.layout();
    CHECK(s.height(g) == doctest::Approx(40));
    CHECK(s.width(g) == doctest::Approx(100));
    CHECK(s.height(a) == doctest::Approx(30));
}

TEST_CASE("flexible rows of an indefinite height take their share of the height that their content gives the grid") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    style.templateColumns = s.track(fixed(100));
    style.templateRows = s.track(minmax(prLayoutTrackBreadthPx(0), prLayoutTrackBreadthFlex(0.5f)));
    PrLayoutNode g = s.grid(s.root, style, 100);
    s.item(g, prLayoutGridStyleDefault(), 200, 200);
    s.layout();
    // Under the max-content constraint the row is half of the item's 200px, which makes the grid 100px tall, and the
    // row is half of that once the grid's height is known.
    CHECK(s.height(g) == doctest::Approx(100));
    PrLayoutUnit sizes[1];
    REQUIRE(prLayoutNodeGridTrackSizes(s.f.tree, g, PrLayoutGridAxis_Rows, sizes, 1) == 1);
    CHECK(prLayoutUnitToPx(sizes[0]) == doctest::Approx(50));
}

TEST_CASE("a spanning item's max-content contribution grows only the tracks whose minimum is max-content") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {fitContent(40), maxContent()};
    style.templateColumns = s.tracks(columnTracks);
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    flex.columnGap = prLayoutLengthPx(5);
    flex.justifyContent = PrLayoutAlignment_Start;
    PrLayoutNode g = s.grid(s.root, style, 100, flex);
    PrLayoutNode a = s.item(g, area(line(1), line(2), PrLayoutGridLine{}, PrLayoutGridLine{}));
    s.word(a, 50);
    PrLayoutNode b = s.item(g, area(line(2), line(1), PrLayoutGridLine{}, line(-1)));
    const float bWords[] = {30, 20, 30};
    s.words(b, bWords);
    s.layout();
    // The second column fits the first item's 50px, and then takes all of the 25px more that the spanning item's 80px
    // needs past the gap. The fit-content column takes none of it.
    PrLayoutUnit sizes[2];
    REQUIRE(prLayoutNodeGridTrackSizes(s.f.tree, g, PrLayoutGridAxis_Columns, sizes, 2) == 2);
    CHECK(prLayoutUnitToPx(sizes[0]) == doctest::Approx(0));
    CHECK(prLayoutUnitToPx(sizes[1]) == doctest::Approx(75));
}

TEST_CASE("a replaced item's percentage size does not floor its track at its natural size") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    PrLayoutNode g = s.grid(s.root, style, 50);
    PrLayoutBoxStyle box = block();
    box.width = prLayoutLengthPercent(200);
    PrLayoutNode image = prLayoutNodeCreateReplaced(s.f.tree, g, s.style(box));
    prLayoutNodeSetNaturalSize(s.f.tree, image, natural(200, 200));
    s.layout();
    // Its automatic minimum is capped by 200% of zero, so the auto column is the grid's 50px, and the image is 200% of
    // that, square.
    CHECK(s.width(image) == doctest::Approx(100));
    CHECK(s.height(image) == doctest::Approx(100));
}

TEST_CASE("tracks that overflow with space-evenly sit at the start, as safe center places them") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    style.templateColumns = s.track(fixed(100));
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    flex.justifyContent = PrLayoutAlignment_SpaceEvenly;
    PrLayoutNode g = s.grid(s.root, style, 50, flex);
    PrLayoutNode a = s.item(g, prLayoutGridStyleDefault(), -1, 20);
    s.layout();
    CHECK(s.left(a) == doctest::Approx(0));
    CHECK(s.width(a) == doctest::Approx(100));
}

TEST_CASE("a grid of a fixed width has the intrinsic sizes of one automatic repetition") {
    Stage s;
    PrLayoutBoxStyle row = block(20);
    row.display = PrLayoutDisplay_Flex;
    row.width = prLayoutLengthPx(100);
    PrLayoutNode container = s.add(s.root, row);
    PrLayoutFlexStyle rigid = prLayoutFlexStyleDefault();
    rigid.shrink = 0;
    s.item(container, prLayoutGridStyleDefault(), 50, -1, rigid);
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack repeated[] = {fixed(50)};
    style.templateColumns = s.repeating(repeated, 0, 1, PrLayoutGridRepeat_AutoFill);
    PrLayoutNode g = s.grid(container, style, 200);
    s.layout();
    // Its automatic minimum as a flex item is its min-content size, one 50px column, so it shrinks to the 50px left.
    CHECK(s.width(g) == doctest::Approx(50));
}

// ---------------------------------------------------------------------------------------------------------------------
// Subgrids

TEST_CASE("a subgrid's items size the parent's tracks that it spans, and are placed in them") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack list[] = {autoTrack(), autoTrack()};
    style.templateColumns = s.tracks(list);
    PrLayoutNode g = s.grid(s.root, style, 300);
    PrLayoutNode sub = s.subgrid(g, columns(line(1), line(-1)));
    PrLayoutNode a = s.item(sub, columns(line(1)), 40, 20);
    PrLayoutNode b = s.item(sub, columns(line(2)), 60, 20);
    PrLayoutNode below = s.item(g, area(line(2), line(2), PrLayoutGridLine{}, PrLayoutGridLine{}), -1, 10);
    s.layout();
    // The free 200px goes to the two auto columns equally, from 40px and 60px.
    CHECK(s.width(sub) == doctest::Approx(300));
    CHECK(s.left(a) == doctest::Approx(0));
    CHECK(s.width(a) == doctest::Approx(40));
    CHECK(s.left(b) == doctest::Approx(140));
    CHECK(s.left(below) == doctest::Approx(140));
    CHECK(s.width(below) == doctest::Approx(160));
}

TEST_CASE("a subgrid's lines take the names of its parent's, and the names of its own list") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack list[] = {fixed(50), fixed(50), fixed(50)};
    const PrLayoutGridLineName names[] = {{1, s.name("middle")}};
    style.templateColumns = s.tracks(list, names);
    PrLayoutNode g = s.grid(s.root, style);
    const PrLayoutGridLineName own[] = {{2, s.name("late")}};
    PrLayoutNode sub = s.subgrid(g, columns(line(1), line(-1)), 0, prLayoutFlexStyleDefault(), s.subgrid(own, 3));
    PrLayoutNode inherited = s.item(sub, columns(line(1, s.name("middle"))), -1, 10);
    PrLayoutNode local = s.item(sub, columns(line(1, s.name("late"))), -1, 10);
    s.layout();
    CHECK(s.left(inherited) == doctest::Approx(50));
    CHECK(s.left(local) == doctest::Approx(100));
}

TEST_CASE("a subgrid's edges are extra margins of its items at its edges, which size the parent's tracks") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack list[] = {autoTrack(), autoTrack()};
    style.templateColumns = s.tracks(list);
    PrLayoutNode g = s.grid(s.root, style);
    PrLayoutNode sub = s.subgrid(g, columns(line(1), line(-1)), 10);
    PrLayoutNode a = s.item(sub, columns(line(1)), 40, 20);
    PrLayoutNode b = s.item(sub, columns(line(2)), 60, 20);
    PrLayoutGridStyle next = area(line(2), line(1), PrLayoutGridLine{}, PrLayoutGridLine{});
    PrLayoutNode first = s.item(g, next, -1, 10);
    s.layout();
    // The padding is room before the first item and after the last one: the auto columns grow from 50px and 70px to
    // share the free 480px.
    CHECK(s.left(a) == doctest::Approx(10));
    CHECK(s.width(first) == doctest::Approx(290));
    CHECK(s.left(b) == doctest::Approx(290));
}

TEST_CASE("half the difference between a subgrid's gap and its parent's is an extra margin between its items") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack list[] = {fixed(100), fixed(100)};
    style.templateColumns = s.tracks(list);
    PrLayoutFlexStyle spaced = prLayoutFlexStyleDefault();
    spaced.columnGap = prLayoutLengthPx(20);
    PrLayoutNode g = s.grid(s.root, style, -1, spaced);
    PrLayoutFlexStyle tight = prLayoutFlexStyleDefault();
    tight.columnGap = prLayoutLengthPx(0);
    PrLayoutNode sub = s.subgrid(g, columns(line(1), line(-1)), 0, tight);
    PrLayoutNode a = s.item(sub, columns(line(1)), -1, 10);
    PrLayoutNode b = s.item(sub, columns(line(2)), -1, 10);
    s.layout();
    // The subgrid's gap of 0 against the parent's 20px gives its items an extra margin of -10px on each side of the
    // inner line, so the stretched items extend into the parent's gap.
    CHECK(s.width(a) == doctest::Approx(110));
    CHECK(s.left(b) == doctest::Approx(110));
    CHECK(s.width(b) == doctest::Approx(110));
}

TEST_CASE("a subgrid with no items keeps the room of its edges in the tracks that it spans") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack list[] = {autoTrack(), autoTrack()};
    style.templateColumns = s.tracks(list);
    PrLayoutBoxStyle shrink = block();
    shrink.display = PrLayoutDisplay_InlineGrid;
    shrink.width = prLayoutLengthAuto();
    PrLayoutNode g = s.add(s.root, shrink, style);
    PrLayoutNode sub = s.subgrid(g, columns(line(1), line(-1)), 15);
    s.layout();
    CHECK(s.width(g) == doctest::Approx(30));
    CHECK(s.width(sub) == doctest::Approx(30));
}

TEST_CASE("a subgrid's items are clamped to its explicit grid, across the flow before they are placed automatically") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack list[] = {fixed(50), fixed(50)};
    style.templateColumns = s.tracks(list);
    PrLayoutNode g = s.grid(s.root, style);
    PrLayoutNode sub = s.subgrid(g, columns(line(1), line(-1)));
    // Column 5 is past the subgrid's two columns, so the item is clamped to the last one, and the next item placed
    // there automatically goes to the next row.
    PrLayoutNode past = s.item(sub, columns(line(5)), -1, 10);
    PrLayoutNode last = s.item(sub, columns(line(2)), -1, 10);
    s.layout();
    CHECK(s.left(past) == doctest::Approx(50));
    CHECK(s.left(last) == doctest::Approx(50));
    CHECK(s.top(last) == doctest::Approx(s.top(past) + 10));
}

TEST_CASE("a subgrid's edge whose track holds none of its items keeps its room in that track alone") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack list[] = {autoTrack(), autoTrack(), autoTrack()};
    style.templateColumns = s.tracks(list);
    PrLayoutBoxStyle shrink = block();
    shrink.display = PrLayoutDisplay_InlineGrid;
    shrink.width = prLayoutLengthAuto();
    PrLayoutNode g = s.add(s.root, shrink, style);
    PrLayoutNode sub = s.subgrid(g, columns(line(1), line(-1)), 15);
    PrLayoutNode a = s.item(sub, columns(line(1)), 40, 10);
    PrLayoutNode below = s.item(g, area(line(2), line(3), PrLayoutGridLine{}, PrLayoutGridLine{}), -1, 10);
    s.layout();
    // The first column holds the item and the padding before it, 55px. The empty middle column takes nothing, and the
    // last one the padding after the subgrid's last track.
    CHECK(s.left(a) == doctest::Approx(15));
    CHECK(s.width(g) == doctest::Approx(70));
    CHECK(s.left(below) == doctest::Approx(55));
    CHECK(s.width(below) == doctest::Approx(15));
}

TEST_CASE("a subgrid's items share the baselines of the rows that it shares with its parent's items") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {fixed(100), fixed(100)};
    style.templateColumns = s.tracks(columnTracks);
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    flex.alignItems = PrLayoutAlignment_Baseline;
    PrLayoutNode g = s.grid(s.root, style, -1, flex);
    // The parent's item ends its line 50px down, pushed by its padding. The subgrid's item, in the same row, follows
    // it.
    PrLayoutBoxStyle padded = block();
    padded.padding[PrRectSide_Top] = prLayoutLengthPx(30);
    PrLayoutNode a = s.add(g, padded, columns(line(1)), flex);
    s.word(a, 20);
    PrLayoutGridStyle placement = columns(line(2));
    placement.templateRows = s.subgrid();
    PrLayoutBoxStyle grid = block();
    grid.display = PrLayoutDisplay_Grid;
    PrLayoutNode sub = s.add(g, grid, placement, flex);
    PrLayoutNode b = s.item(sub, prLayoutGridStyleDefault(), -1, -1, flex);
    s.word(b, 20);
    s.layout();
    CHECK(s.top(a) == doctest::Approx(0));
    CHECK(s.top(b) == doctest::Approx(30));
    CHECK(s.height(g) == doctest::Approx(50));
}

TEST_CASE("a subgrid along the rows sizes the parent's rows that it spans with its items") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {fixed(100), fixed(50)};
    const PrLayoutGridTrack rowTracks[] = {autoTrack(), autoTrack()};
    style.templateColumns = s.tracks(columnTracks);
    style.templateRows = s.tracks(rowTracks);
    PrLayoutNode g = s.grid(s.root, style);
    PrLayoutGridStyle placement = area(line(1), line(1), line(-1), PrLayoutGridLine{});
    placement.templateRows = s.subgrid();
    PrLayoutBoxStyle grid = block();
    grid.display = PrLayoutDisplay_Grid;
    PrLayoutNode sub = s.add(g, grid, placement);
    PrLayoutNode a = s.item(sub, rows(line(1)), -1, 30);
    PrLayoutNode b = s.item(sub, rows(line(2)), -1, 50);
    PrLayoutNode beside = s.item(g, area(line(2), line(2), PrLayoutGridLine{}, PrLayoutGridLine{}), -1, 10);
    s.layout();
    CHECK(s.top(a) == doctest::Approx(0));
    CHECK(s.top(b) == doctest::Approx(30));
    CHECK(s.top(beside) == doctest::Approx(30));
    CHECK(s.height(sub) == doctest::Approx(80));
}

TEST_CASE("a subgrid's percentage padding along a subgridded axis takes room in the parent's tracks") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {fixed(200), fixed(50)};
    const PrLayoutGridTrack rowTracks[] = {autoTrack(), autoTrack()};
    style.templateColumns = s.tracks(columnTracks);
    style.templateRows = s.tracks(rowTracks);
    PrLayoutNode g = s.grid(s.root, style);
    PrLayoutGridStyle placement = area(line(1), line(1), line(-1), PrLayoutGridLine{});
    placement.templateRows = s.subgrid();
    PrLayoutBoxStyle grid = block();
    grid.display = PrLayoutDisplay_Grid;
    grid.padding[PrRectSide_Top] = prLayoutLengthPercent(10);
    PrLayoutNode sub = s.add(g, grid, placement);
    PrLayoutNode a = s.item(sub, rows(line(1)), -1, 30);
    PrLayoutNode beside = s.item(g, area(line(2), line(2), PrLayoutGridLine{}, PrLayoutGridLine{}), -1, 10);
    s.layout();
    // The padding is 10% of the subgrid's 200px column, which the first row holds before the item.
    CHECK(s.top(a) == doctest::Approx(20));
    CHECK(s.top(beside) == doctest::Approx(50));
}

TEST_CASE("a subgrid's standalone axis repeats automatically to fill the size that the parent's track gives it") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {fixed(300), fixed(50)};
    const PrLayoutGridTrack rowTracks[] = {autoTrack(), autoTrack(), autoTrack()};
    style.templateColumns = s.tracks(columnTracks);
    style.templateRows = s.tracks(rowTracks);
    PrLayoutNode g = s.grid(s.root, style);
    PrLayoutGridStyle placement = area(line(1), line(1), line(-1), PrLayoutGridLine{});
    placement.templateRows = s.subgrid();
    const PrLayoutGridTrack repeated[] = {fixed(100)};
    placement.templateColumns = s.repeating(repeated, 0, 1, PrLayoutGridRepeat_AutoFill);
    PrLayoutBoxStyle grid = block();
    grid.display = PrLayoutDisplay_Grid;
    PrLayoutNode sub = s.add(g, grid, placement);
    PrLayoutNode a = s.item(sub, prLayoutGridStyleDefault(), -1, 20);
    PrLayoutNode b = s.item(sub, prLayoutGridStyleDefault(), -1, 20);
    s.item(sub, prLayoutGridStyleDefault(), -1, 20);
    PrLayoutNode beside = s.item(g, area(line(3), line(2), PrLayoutGridLine{}, PrLayoutGridLine{}), -1, 5);
    s.layout();
    // Three columns fit the subgrid's 300px, so its items share the first row, which alone has a size.
    CHECK(s.top(b) == doctest::Approx(s.top(a)));
    CHECK(s.left(b) - s.left(a) == doctest::Approx(100));
    CHECK(s.top(beside) - s.top(g) == doctest::Approx(20));
}

TEST_CASE("a subgrid inside a subgrid takes the tracks of the outermost grid, whose tracks its items size") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack list[] = {autoTrack(), autoTrack()};
    style.templateColumns = s.tracks(list);
    PrLayoutNode g = s.grid(s.root, style, 300);
    PrLayoutNode outer = s.subgrid(g, columns(line(1), line(-1)), 5);
    PrLayoutNode inner = s.subgrid(outer, columns(line(1), line(-1)), 5);
    PrLayoutNode a = s.item(inner, columns(line(1)), 40, 20);
    PrLayoutNode b = s.item(inner, columns(line(2)), 60, 20);
    PrLayoutNode below = s.item(g, area(line(2), line(2), PrLayoutGridLine{}, PrLayoutGridLine{}), -1, 10);
    s.layout();
    // The columns start from 50px and 70px with both subgrids' padding, and share the free 180px.
    CHECK(s.left(a) - s.left(g) == doctest::Approx(10));
    CHECK(s.left(below) - s.left(g) == doctest::Approx(140));
    CHECK(s.left(b) - s.left(g) == doctest::Approx(140));
}

TEST_CASE("a subgrid that runs opposite to its parent maps its first track to the parent's last") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack list[] = {fixed(50), fixed(100)};
    style.templateColumns = s.tracks(list);
    PrLayoutNode g = s.grid(s.root, style);
    s.font.direction = PrTextDirection_Rtl;
    PrLayoutNode sub = s.subgrid(g, columns(line(1), line(-1)));
    PrLayoutNode first = s.item(sub, columns(line(1)), -1, 10);
    PrLayoutNode second = s.item(sub, columns(line(2)), -1, 10);
    s.layout();
    CHECK(s.left(first) - s.left(g) == doctest::Approx(50));
    CHECK(s.width(first) == doctest::Approx(100));
    CHECK(s.left(second) - s.left(g) == doctest::Approx(0));
    CHECK(s.width(second) == doctest::Approx(50));
}

TEST_CASE("an orthogonal subgrid's rows run along its parent's columns") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack list[] = {fixed(50), fixed(100)};
    style.templateColumns = s.tracks(list);
    PrLayoutNode g = s.grid(s.root, style);
    PrLayoutGridStyle placement = columns(line(1), line(-1));
    placement.templateRows = s.subgrid();
    PrLayoutBoxStyle grid = block();
    grid.display = PrLayoutDisplay_Grid;
    grid.height = prLayoutLengthPx(40);
    s.font.writingMode = PrLayoutWritingMode_VerticalLr;
    PrLayoutNode sub = s.add(g, grid, placement);
    PrLayoutNode first = s.item(sub, rows(line(1)));
    PrLayoutNode second = s.item(sub, rows(line(2)));
    s.layout();
    // In vertical-lr the subgrid's rows go left to right, as the parent's columns do.
    CHECK(s.left(first) - s.left(g) == doctest::Approx(0));
    CHECK(s.width(first) == doctest::Approx(50));
    CHECK(s.left(second) - s.left(g) == doctest::Approx(50));
    CHECK(s.width(second) == doctest::Approx(100));
}

TEST_CASE("a parent's item aligned by its baseline follows the baseline of a subgrid's item in its row") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack columnTracks[] = {fixed(100), fixed(100)};
    style.templateColumns = s.tracks(columnTracks);
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    flex.alignItems = PrLayoutAlignment_Baseline;
    PrLayoutNode g = s.grid(s.root, style, -1, flex);
    PrLayoutNode a = s.add(g, block(), columns(line(1)), flex);
    s.word(a, 20);
    PrLayoutGridStyle placement = columns(line(2));
    placement.templateRows = s.subgrid();
    PrLayoutBoxStyle grid = block();
    grid.display = PrLayoutDisplay_Grid;
    PrLayoutNode sub = s.add(g, grid, placement, flex);
    PrLayoutBoxStyle padded = block();
    padded.padding[PrRectSide_Top] = prLayoutLengthPx(30);
    PrLayoutNode b = s.add(sub, padded, prLayoutGridStyleDefault(), flex);
    s.word(b, 20);
    s.layout();
    CHECK(s.top(b) - s.top(g) == doctest::Approx(0));
    CHECK(s.top(a) - s.top(g) == doctest::Approx(30));
    CHECK(s.height(g) == doctest::Approx(50));
}

TEST_CASE("a grid container with layout containment or a size query container is no subgrid") {
    for (uint32_t kind = 0; kind < 2; ++kind) {
        CAPTURE(kind);
        Stage s;
        PrLayoutGridStyle style = prLayoutGridStyleDefault();
        const PrLayoutGridTrack list[] = {fixed(50), fixed(100)};
        style.templateColumns = s.tracks(list);
        PrLayoutNode g = s.grid(s.root, style);
        PrLayoutGridStyle placement = columns(line(1), line(-1));
        placement.templateColumns = s.subgrid();
        PrLayoutBoxStyle grid = block();
        grid.display = PrLayoutDisplay_Grid;
        grid.containLayout = kind == 0;
        grid.containerType = kind == 1 ? PrLayoutContainerType_InlineSize : PrLayoutContainerType_Normal;
        PrLayoutNode sub = s.add(g, grid, placement);
        PrLayoutNode second = s.item(sub, columns(line(2)), -1, 10);
        s.layout();
        // Its subgrid template is none, so its two implicit auto columns share its 150px, where a subgrid's would be
        // the parent's 50px and 100px.
        CHECK(s.left(second) - s.left(g) == doctest::Approx(75));
        CHECK(s.width(second) == doctest::Approx(75));
    }
}

TEST_CASE("a grid with size containment and no explicit intrinsic size is as large as its explicit tracks alone") {
    // A floated grid of one 100px column and one 50px row holds an item larger than both and one more, which an
    // implicit row would hold. Containment sizes the grid with none of its items.
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    style.templateColumns = s.track(fixed(100));
    style.templateRows = s.track(fixed(50));
    PrLayoutBoxStyle box = block();
    box.display = PrLayoutDisplay_Grid;
    box.floating = PrLayoutFloat_Left;
    box.containInline = 1;
    box.containBlock = 1;
    PrLayoutNode g = s.add(s.root, box, style);
    s.item(g, prLayoutGridStyleDefault(), 200, 200);
    s.item(g, prLayoutGridStyleDefault(), 20, 20);
    s.layout();
    CHECK(verified(s.f.tree));
    CHECK(s.width(g) == 100);
    CHECK(s.height(g) == 50);
}

TEST_CASE("flexible rows share the block size that size containment gives a grid") {
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack rowTracks[] = {fr(1), fr(1)};
    style.templateRows = s.tracks(rowTracks);
    PrLayoutBoxStyle box = block();
    box.display = PrLayoutDisplay_Grid;
    box.containInline = 1;
    box.containBlock = 1;
    box.containIntrinsicHeight = prLayoutLengthPx(80);
    PrLayoutNode g = s.add(s.root, box, style);
    PrLayoutNode a = s.item(g);
    PrLayoutNode b = s.item(g);
    s.layout();
    CHECK(verified(s.f.tree));
    CHECK(s.height(g) == 80);
    CHECK(s.height(a) == 40);
    CHECK(s.top(b) == 40);
    CHECK(s.height(b) == 40);
}

TEST_CASE("the limits of a grid with size containment set the repetitions of its automatic rows") {
    // Rows of repeat(auto-fill, 50px): two fit a maximum of 120px, and three fill a minimum of 120px.
    Stage s;
    PrLayoutGridStyle style = prLayoutGridStyleDefault();
    const PrLayoutGridTrack repeated[] = {fixed(50)};
    style.templateRows = s.repeating(repeated, 0, 1, PrLayoutGridRepeat_AutoFill);
    PrLayoutBoxStyle box = block();
    box.display = PrLayoutDisplay_Grid;
    box.containInline = 1;
    box.containBlock = 1;
    PrLayoutBoxStyle most = box;
    most.maxHeight = prLayoutLengthPx(120);
    PrLayoutNode capped = s.add(s.root, most, style);
    PrLayoutBoxStyle least = box;
    least.minHeight = prLayoutLengthPx(120);
    PrLayoutNode floored = s.add(s.root, least, style);
    s.layout();
    CHECK(verified(s.f.tree));
    CHECK(s.height(capped) == 100);
    CHECK(s.height(floored) == 150);
}
