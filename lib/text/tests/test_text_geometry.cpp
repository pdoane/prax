// The geometry of shown text: hit testing, carets, the rectangles and the text of a range, and selection, against a
// geometry whose lines a test lays out by hand, so that bidi, vertical lines and nodes in blocks are each exact.

#include "pr/array.h"
#include "pr/span.h"
#include "pr/string.h"
#include "pr/text_selection.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// A node of the text, and what separates it from the node before it.
struct Node {
    uint64_t id;
    const char* text;
    PrTextSeparation before;
};

// The bytes from `start` to `end` of a node, shown in one direction, each byte a cluster ten units along.
struct Run {
    uint64_t node;
    uint32_t start;
    uint32_t end;
    bool rtl;
};

// A line: its runs from its line-left end, and its paragraph's direction.
struct LineDesc {
    Span<const Run> runs;
    PrTextDirection direction;
};

// How far apart a line's clusters stand along it, and its lines across.
constexpr float kAdvance = 10;
constexpr float kLineSize = 20;

// The extent across of the space of vertical lines, which stack leftward from its right edge.
constexpr float kColumns = 200;

// A geometry of lines laid out by hand. Each line's stops are where its runs' clusters meet, as a layout places them:
// where two runs meet, each has a stop, and a run's last stop in the order of the text stands upstream.
struct Shown {
    Array<Node> nodes;
    Array<PrTextLineStop> stops;
    struct Placed {
        uint32_t first;
        uint32_t count;
        PrTextDirection direction;
        uint32_t startStop;
        uint32_t endStop;
        PrRect bounds;
    };
    Array<Placed> lines;
    PrTextFlow flow;
    bool ordered;
    PrTextGeometry geometry{};

    Shown(Span<const Node> textNodes, Span<const LineDesc> lineDescs, PrTextFlow lineFlow = PrTextFlow_HorizontalTb,
            bool hasOrder = false) : flow(lineFlow), ordered(hasOrder) {
        nodes.append(textNodes);
        for (uint32_t l = 0; l < lineDescs.count(); ++l)
            place(lineDescs[l], l);
        geometry = PrTextGeometry{
            .context = this,
            .line = line,
            .nodeText = nodeText,
            .nodeStep = nodeStep,
            .nodeOrder = ordered ? nodeOrder : nullptr,
            .lineNear = lineNear,
        };
    }

    uint32_t rank(uint64_t node) const {
        for (uint32_t i = 0; i < nodes.count(); ++i) {
            if (nodes[i].id == node)
                return i;
        }
        return UINT32_MAX;
    }

    void place(const LineDesc& desc, uint32_t index) {
        Placed placed{.first = stops.count(), .direction = desc.direction};
        float x = 0;
        for (const Run& run : desc.runs) {
            for (uint32_t k = 0; k <= run.end - run.start; ++k) {
                uint32_t offset = run.rtl ? run.end - k : run.start + k;
                bool ends = offset == run.end && run.end > run.start;
                PrTextAffinity affinity = ends ? PrTextAffinity_Upstream : PrTextAffinity_Downstream;
                PrTextLineStop stop{{run.node, offset, affinity}, x + kAdvance * float(k)};
                // Where two runs meet at one place of one offset, the place is one stop, with the text after it.
                if (stops.count() > placed.first && stops.last().position.node == run.node &&
                        stops.last().position.offset == offset && stops.last().along == stop.along) {
                    stops.last().position.affinity = PrTextAffinity_Downstream;
                    continue;
                }
                stops.push(stop);
            }
            x += kAdvance * float(run.end - run.start);
        }
        placed.count = stops.count() - placed.first;
        uint64_t lowest = UINT64_MAX;
        uint64_t highest = 0;
        for (uint32_t i = 0; i < placed.count; ++i) {
            PrTextPosition p = stops[placed.first + i].position;
            uint64_t key = (uint64_t(rank(p.node)) << 32) | p.offset;
            if (key < lowest || (key == lowest && p.affinity == PrTextAffinity_Downstream)) {
                lowest = key;
                placed.startStop = i;
            }
            if (key > highest || (key == highest && p.affinity == PrTextAffinity_Upstream)) {
                highest = key;
                placed.endStop = i;
            }
        }
        float across = kLineSize * float(index);
        switch (flow) {
            case PrTextFlow_HorizontalTb: placed.bounds = PrRect{0, across, x, across + kLineSize}; break;
            case PrTextFlow_SidewaysLr: placed.bounds = PrRect{across, -x, across + kLineSize, 0}; break;
            default: placed.bounds = PrRect{kColumns - across - kLineSize, 0, kColumns - across, x}; break;
        }
        lines.push(placed);
    }

    PrTextLine answer(uint32_t index) const {
        const Placed& p = lines[index];
        return PrTextLine{
            .stops = stops.data() + p.first,
            .stopCount = p.count,
            .flow = flow,
            .direction = p.direction,
            .startStop = p.startStop,
            .endStop = p.endStop,
            .bounds = p.bounds,
        };
    }

    // Returns the line that holds `at`: one with its stop, on its side if two lines have it.
    uint32_t holding(PrTextPosition at) const {
        uint32_t found = UINT32_MAX;
        for (uint32_t l = 0; l < lines.count(); ++l) {
            for (uint32_t i = 0; i < lines[l].count; ++i) {
                PrTextPosition p = stops[lines[l].first + i].position;
                if (p.node != at.node || p.offset != at.offset)
                    continue;
                if (p.affinity == at.affinity)
                    return l;
                found = found == UINT32_MAX ? l : found;
            }
        }
        return found;
    }

    static bool line(void* PR_NULLABLE context, PrTextPosition at, PrTextStep step, PrTextLine* out) {
        const Shown& s = *static_cast<const Shown*>(context);
        uint32_t l = s.holding(at);
        if (l == UINT32_MAX)
            return false;
        if (step == PrTextStep_Next)
            ++l;
        else if (step == PrTextStep_Previous)
            l = l == 0 ? UINT32_MAX : l - 1;
        if (l >= s.lines.count())
            return false;
        *out = s.answer(l);
        return true;
    }

    static bool lineNear(void* PR_NULLABLE context, PrVec2 point, PrTextLine* out) {
        const Shown& s = *static_cast<const Shown*>(context);
        bool horizontal = s.flow == PrTextFlow_HorizontalTb;
        float nearest = 1e30f;
        for (uint32_t l = 0; l < s.lines.count(); ++l) {
            const PrRect& b = s.lines[l].bounds;
            float v = horizontal ? point.y : point.x;
            float low = horizontal ? b.top : b.left;
            float high = horizontal ? b.bottom : b.right;
            float distance = v < low ? low - v : v > high ? v - high : 0;
            if (distance < nearest) {
                nearest = distance;
                *out = s.answer(l);
            }
        }
        return s.lines.count() != 0;
    }

    static PrStringView nodeText(void* PR_NULLABLE context, uint64_t node) {
        const Shown& s = *static_cast<const Shown*>(context);
        return s.nodes[s.rank(node)].text;
    }

    static uint64_t nodeStep(void* PR_NULLABLE context, uint64_t node, PrTextStep step, PrTextSeparation* separation) {
        const Shown& s = *static_cast<const Shown*>(context);
        uint32_t i = s.rank(node);
        *separation = PrTextSeparation_None;
        if (step == PrTextStep_Next && i + 1 < s.nodes.count()) {
            *separation = s.nodes[i + 1].before;
            return s.nodes[i + 1].id;
        }
        if (step == PrTextStep_Previous && i > 0) {
            *separation = s.nodes[i].before;
            return s.nodes[i - 1].id;
        }
        return 0;
    }

    static int32_t nodeOrder(void* PR_NULLABLE context, uint64_t a, uint64_t b) {
        const Shown& s = *static_cast<const Shown*>(context);
        return int32_t(s.rank(a)) - int32_t(s.rank(b));
    }
};

PrTextPosition at(uint64_t node, uint32_t offset, PrTextAffinity affinity = PrTextAffinity_Downstream) {
    return PrTextPosition{node, offset, affinity};
}

bool same(PrTextPosition a, PrTextPosition b) {
    return a.node == b.node && a.offset == b.offset;
}

// Returns the rectangles of the range from `start` to `end`.
Array<PrRect> rectsOf(const Shown& s, PrTextPosition start, PrTextPosition end) {
    uint32_t count = prTextRangeRects(&s.geometry, start, end, nullptr, 0);
    Array<PrRect> rects(count);
    prTextRangeRects(&s.geometry, start, end, rects.data(), count);
    return rects;
}

// Returns the text of the range from `start` to `end`.
String textOf(const Shown& s, PrTextPosition start, PrTextPosition end) {
    PrRawString raw = prTextRangeText(&s.geometry, start, end);
    String text(prRawStringView(&raw));
    prRawStringReset(&raw);
    return text;
}

// A line of one node, left to right.
const Node kHello[] = {{1, "hello world", PrTextSeparation_None}};
const Run kHelloRuns[] = {{1, 0, 11, false}};
const LineDesc kHelloLine[] = {{kHelloRuns, PrTextDirection_Ltr}};

// A right-to-left line of one node.
const Node kRtl[] = {{1, "abcdef", PrTextSeparation_None}};
const Run kRtlRuns[] = {{1, 0, 6, true}};
const LineDesc kRtlLine[] = {{kRtlRuns, PrTextDirection_Rtl}};

// A left-to-right line whose text ends in a right-to-left run: "abc " shows as is, and "xyz" reversed after it.
const Node kMixed[] = {{1, "abc xyz", PrTextSeparation_None}};
const Run kMixedRuns[] = {{1, 0, 4, false}, {1, 4, 7, true}};
const LineDesc kMixedLine[] = {{kMixedRuns, PrTextDirection_Ltr}};

// A paragraph of two nodes on one line, a block of one node, and a paragraph after a paragraph break.
const Node kBlocks[] = {
    {1, "Hello ", PrTextSeparation_None},
    {2, "world", PrTextSeparation_None},
    {3, "Next block", PrTextSeparation_Line},
    {4, "End", PrTextSeparation_Paragraph},
};
const Run kBlocksFirst[] = {{1, 0, 6, false}, {2, 0, 5, false}};
const Run kBlocksSecond[] = {{3, 0, 10, false}};
const Run kBlocksThird[] = {{4, 0, 3, false}};
const LineDesc kBlocksLines[] = {
    {kBlocksFirst, PrTextDirection_Ltr},
    {kBlocksSecond, PrTextDirection_Ltr},
    {kBlocksThird, PrTextDirection_Ltr},
};

// A word split across two nodes of one paragraph.
const Node kSplit[] = {{1, "foo", PrTextSeparation_None}, {2, "bar baz", PrTextSeparation_None}};
const Run kSplitRuns[] = {{1, 0, 3, false}, {2, 0, 7, false}};
const LineDesc kSplitLine[] = {{kSplitRuns, PrTextDirection_Ltr}};

// Two vertical lines of one node each, of two blocks.
const Node kColumnsText[] = {{1, "abc", PrTextSeparation_None}, {2, "defg", PrTextSeparation_Line}};
const Run kColumnFirst[] = {{1, 0, 3, false}};
const Run kColumnSecond[] = {{2, 0, 4, false}};
const LineDesc kColumnLines[] = {{kColumnFirst, PrTextDirection_Ltr}, {kColumnSecond, PrTextDirection_Ltr}};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a point hits the nearest caret on the nearest line") {
    Shown s(kHello, kHelloLine);
    PrTextPosition hit{};
    REQUIRE(prTextPositionFromPoint(&s.geometry, PrVec2{23, 10}, &hit));
    CHECK(same(hit, at(1, 2)));
    REQUIRE(prTextPositionFromPoint(&s.geometry, PrVec2{27, 10}, &hit));
    CHECK(same(hit, at(1, 3)));
    REQUIRE(prTextPositionFromPoint(&s.geometry, PrVec2{-40, -40}, &hit));
    CHECK(same(hit, at(1, 0)));
    REQUIRE(prTextPositionFromPoint(&s.geometry, PrVec2{500, 300}, &hit));
    CHECK(same(hit, at(1, 11)));
}

TEST_CASE("a point on a right-to-left line hits its offsets in reverse") {
    Shown s(kRtl, kRtlLine);
    PrTextPosition hit{};
    REQUIRE(prTextPositionFromPoint(&s.geometry, PrVec2{12, 10}, &hit));
    CHECK(same(hit, at(1, 5)));
    REQUIRE(prTextPositionFromPoint(&s.geometry, PrVec2{58, 10}, &hit));
    CHECK(same(hit, at(1, 0)));
}

TEST_CASE("at a change of direction, the point's side chooses which of two carets it hits") {
    Shown s(kMixed, kMixedLine);
    PrTextPosition hit{};
    REQUIRE(prTextPositionFromPoint(&s.geometry, PrVec2{38, 10}, &hit));
    CHECK(same(hit, at(1, 4)));
    CHECK(hit.affinity == PrTextAffinity_Upstream);
    REQUIRE(prTextPositionFromPoint(&s.geometry, PrVec2{42, 10}, &hit));
    CHECK(same(hit, at(1, 7)));
    REQUIRE(prTextPositionFromPoint(&s.geometry, PrVec2{68, 10}, &hit));
    CHECK(same(hit, at(1, 4)));
    CHECK(hit.affinity == PrTextAffinity_Downstream);
}

TEST_CASE("a point hits vertical and upward lines along their axes") {
    Shown down(kColumnsText, kColumnLines, PrTextFlow_VerticalRl);
    PrTextPosition hit{};
    // The first line is the rightmost column, and runs down.
    REQUIRE(prTextPositionFromPoint(&down.geometry, PrVec2{190, 12}, &hit));
    CHECK(same(hit, at(1, 1)));
    REQUIRE(prTextPositionFromPoint(&down.geometry, PrVec2{170, 31}, &hit));
    CHECK(same(hit, at(2, 3)));
    Shown up(kColumnsText, kColumnLines, PrTextFlow_SidewaysLr);
    REQUIRE(prTextPositionFromPoint(&up.geometry, PrVec2{5, -12}, &hit));
    CHECK(same(hit, at(1, 1)));
    REQUIRE(prTextPositionFromPoint(&up.geometry, PrVec2{25, -29}, &hit));
    CHECK(same(hit, at(2, 3)));
}

TEST_CASE("a caret spans its line across, at its place along it") {
    Shown s(kHello, kHelloLine);
    PrRect caret{};
    REQUIRE(prTextCaretRect(&s.geometry, at(1, 3), &caret));
    CHECK(caret == PrRect{30, 0, 30, kLineSize});
    Shown down(kColumnsText, kColumnLines, PrTextFlow_VerticalRl);
    REQUIRE(prTextCaretRect(&down.geometry, at(2, 1), &caret));
    CHECK(caret == PrRect{kColumns - 2 * kLineSize, 10, kColumns - kLineSize, 10});
}

TEST_CASE("a range's rectangles merge along a line, and part into a rectangle for each run in bidi text") {
    Shown s(kHello, kHelloLine);
    Array<PrRect> rects = rectsOf(s, at(1, 2), at(1, 9));
    REQUIRE(rects.count() == 1);
    CHECK(rects[0] == PrRect{20, 0, 90, kLineSize});
    CHECK(rectsOf(s, at(1, 4), at(1, 4)).count() == 0);

    // "bc " shows on the left, and "x" at the far end of the reversed run.
    Shown mixed(kMixed, kMixedLine);
    rects = rectsOf(mixed, at(1, 1), at(1, 5));
    REQUIRE(rects.count() == 2);
    CHECK(rects[0] == PrRect{10, 0, 40, kLineSize});
    CHECK(rects[1] == PrRect{60, 0, 70, kLineSize});

    Shown rtl(kRtl, kRtlLine);
    rects = rectsOf(rtl, at(1, 1), at(1, 3));
    REQUIRE(rects.count() == 1);
    CHECK(rects[0] == PrRect{30, 0, 50, kLineSize});
}

TEST_CASE("a range's rectangles cross lines and nodes, and lie across vertical lines") {
    Shown s(kBlocks, kBlocksLines);
    Array<PrRect> rects = rectsOf(s, at(1, 2), at(3, 4));
    REQUIRE(rects.count() == 2);
    CHECK(rects[0] == PrRect{20, 0, 110, kLineSize});
    CHECK(rects[1] == PrRect{0, kLineSize, 40, 2 * kLineSize});
    // Without an order of its nodes, the geometry steps between them.
    Shown down(kColumnsText, kColumnLines, PrTextFlow_VerticalRl);
    rects = rectsOf(down, at(1, 1), at(2, 2));
    REQUIRE(rects.count() == 2);
    CHECK(rects[0] == PrRect{kColumns - kLineSize, 10, kColumns, 30});
    CHECK(rects[1] == PrRect{kColumns - 2 * kLineSize, 0, kColumns - kLineSize, 20});
    Shown up(kColumnsText, kColumnLines, PrTextFlow_SidewaysLr);
    rects = rectsOf(up, at(1, 1), at(1, 3));
    REQUIRE(rects.count() == 1);
    CHECK(rects[0] == PrRect{0, -30, kLineSize, -10});
}

TEST_CASE("a range's text joins its nodes with what separates them") {
    Shown s(kBlocks, kBlocksLines, PrTextFlow_HorizontalTb, true);
    CHECK(textOf(s, at(1, 2), at(1, 5)) == "llo");
    CHECK(textOf(s, at(1, 2), at(3, 4)) == "llo world\nNext");
    CHECK(textOf(s, at(2, 0), at(4, 3)) == "world\nNext block\n\nEnd");
}

TEST_CASE("positions order across nodes, with or without the geometry's order of them") {
    Shown stepped(kBlocks, kBlocksLines);
    Shown ordered(kBlocks, kBlocksLines, PrTextFlow_HorizontalTb, true);
    const Shown* both[] = {&stepped, &ordered};
    for (const Shown* s : both) {
        CHECK(prTextPositionCompare(&s->geometry, at(1, 5), at(3, 0)) < 0);
        CHECK(prTextPositionCompare(&s->geometry, at(4, 0), at(2, 3)) > 0);
        CHECK(prTextPositionCompare(&s->geometry, at(2, 3), at(2, 3, PrTextAffinity_Upstream)) == 0);
    }
}

TEST_CASE("a press selects the character, word, line or paragraph under it") {
    Shown s(kBlocks, kBlocksLines);
    PrTextSelection selection{};
    REQUIRE(prTextSelectionAtPoint(&s.geometry, PrVec2{78, 5}, PrTextUnit_Character, &selection));
    CHECK(same(selection.focus, at(2, 2)));
    CHECK(prTextSelectionIsCollapsed(selection));
    // The right half of a word's last letter is still over the word.
    REQUIRE(prTextSelectionAtPoint(&s.geometry, PrVec2{108, 5}, PrTextUnit_Word, &selection));
    CHECK(same(selection.anchor, at(2, 0)));
    CHECK(same(selection.focus, at(2, 5)));
    REQUIRE(prTextSelectionAtPoint(&s.geometry, PrVec2{30, 25}, PrTextUnit_Line, &selection));
    CHECK(same(selection.anchor, at(3, 0)));
    CHECK(same(selection.focus, at(3, 10)));
    REQUIRE(prTextSelectionAtPoint(&s.geometry, PrVec2{10, 5}, PrTextUnit_Paragraph, &selection));
    CHECK(same(selection.anchor, at(1, 0)));
    CHECK(same(selection.focus, at(2, 5)));
    REQUIRE(prTextSelectionAtPoint(&s.geometry, PrVec2{10, 5}, PrTextUnit_All, &selection));
    CHECK(same(selection.anchor, at(1, 0)));
    CHECK(same(selection.focus, at(4, 3)));
}

TEST_CASE("a word spans the nodes of a paragraph") {
    Shown s(kSplit, kSplitLine);
    PrTextSelection selection{};
    REQUIRE(prTextSelectionAtPoint(&s.geometry, PrVec2{12, 5}, PrTextUnit_Word, &selection));
    CHECK(same(selection.anchor, at(1, 0)));
    CHECK(same(selection.focus, at(2, 3)));
    CHECK(textOf(s, selection.anchor, selection.focus) == "foobar");
}

TEST_CASE("a drag keeps the unit that its press selected, and reaches the unit at the point") {
    Shown s(kHello, kHelloLine);
    PrTextSelection initial{};
    REQUIRE(prTextSelectionAtPoint(&s.geometry, PrVec2{72, 5}, PrTextUnit_Word, &initial));
    CHECK(same(initial.anchor, at(1, 6)));
    CHECK(same(initial.focus, at(1, 11)));
    PrTextSelection dragged{};
    REQUIRE(prTextSelectionExtendToPoint(&s.geometry, initial, PrVec2{12, 5}, PrTextUnit_Word, &dragged));
    CHECK(same(dragged.anchor, at(1, 11)));
    CHECK(same(dragged.focus, at(1, 0)));
    REQUIRE(prTextSelectionExtendToPoint(&s.geometry, initial, PrVec2{80, 5}, PrTextUnit_Word, &dragged));
    CHECK(same(dragged.anchor, at(1, 6)));
    CHECK(same(dragged.focus, at(1, 11)));
    PrTextSelection press{.anchor = at(1, 3), .focus = at(1, 3)};
    REQUIRE(prTextSelectionExtendToPoint(&s.geometry, press, PrVec2{61, 5}, PrTextUnit_Character, &dragged));
    CHECK(same(dragged.anchor, at(1, 3)));
    CHECK(same(dragged.focus, at(1, 6)));
}

TEST_CASE("motion extends a selection by cluster, word, line, line boundary and the whole text") {
    Shown s(kBlocks, kBlocksLines);
    PrTextSelection selection{.anchor = at(1, 1), .focus = at(1, 1)};
    auto extend = [&](PrTextMotion motion) {
        selection = prTextSelectionMove(&s.geometry, selection, motion, PrTextSelectionMove_Extend);
        CHECK(same(selection.anchor, at(1, 1)));
    };
    extend(PrTextMotion_ClusterAfter);
    CHECK(same(selection.focus, at(1, 2)));
    extend(PrTextMotion_WordAfter);
    CHECK(same(selection.focus, at(1, 5)));
    extend(PrTextMotion_LineEnd);
    CHECK(same(selection.focus, at(2, 5)));
    extend(PrTextMotion_LineNext);
    CHECK(same(selection.focus, at(3, 10)));
    extend(PrTextMotion_TextEnd);
    CHECK(same(selection.focus, at(4, 3)));
    PrTextPosition start{};
    PrTextPosition end{};
    prTextSelectionRange(&s.geometry, selection, &start, &end);
    CHECK(textOf(s, start, end) == "ello world\nNext block\n\nEnd");

    // A collapsing motion goes to the end of the selection that it goes toward.
    PrTextSelection left = prTextSelectionMove(&s.geometry, selection, PrTextMotion_Left, PrTextSelectionMove_Collapse);
    CHECK(same(left.focus, at(1, 1)));
    CHECK(prTextSelectionIsCollapsed(left));
}

TEST_CASE("text's own lines serve when no layout shows it") {
    PrStringView text = "ab\ncd";
    PrTextGeometry g = prTextGeometryFromText(text, 1, PrTextDirection_Ltr);
    PrTextPosition position{1, 1, PrTextAffinity_Downstream};
    PrTextPosition walked[4];
    for (PrTextPosition& w : walked) {
        float goal = 0;
        bool hasGoal = false;
        position = prTextMotionMove(&g, position, PrTextMotion_Right, &goal, &hasGoal);
        w = position;
    }
    CHECK(walked[0].offset == 2);
    CHECK(walked[1].offset == 3);
    CHECK(walked[2].offset == 4);
    CHECK(walked[3].offset == 5);
    float goal = 0;
    bool hasGoal = false;
    CHECK(prTextMotionMove(&g, at(1, 1), PrTextMotion_LineNext, &goal, &hasGoal).offset == 4);
    // Line `i` lies from `i` to `i + 1` across, a unit for each cluster along it.
    PrTextPosition hit{};
    REQUIRE(prTextPositionFromPoint(&g, PrVec2{1.2f, 1.5f}, &hit));
    CHECK(hit.offset == 4);
    PrRect rects[2];
    REQUIRE(prTextRangeRects(&g, at(1, 1), at(1, 4), rects, 2) == 2);
    CHECK(rects[0] == PrRect{1, 0, 2, 1});
    CHECK(rects[1] == PrRect{0, 1, 1, 2});
    prTextGeometryReset(&g);
}
