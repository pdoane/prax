#include "pr/layout_text_geometry.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/float.h"
#include "pr/layout_unit.h"
#include "pr/raw_array.h"

namespace pr_impl {

namespace {

// The geometry of what a layout tree shows.
struct LayoutLines {
    PrLayoutTree* tree;
    PrLayoutNode root;
    PrLayoutNodeFilter filter;      // the text nodes that the geometry leaves out
    bool flat;                      // text nodes show `text`, and offsets count in it
    PrStringView text;
    uint64_t flatNode;                       // the node of a position in flat text
    const PrLayoutTextRun* PR_NULLABLE runs; // the nodes of flat text, or `ownRun`
    uint32_t runCount;
    PrLayoutTextRun ownRun;
    RawArray<PrLayoutLineStop> found;
    RawArray<PrTextLineStop> stops;
    RawArray<PrTextLineStop> nearStops;     // the stops of the line nearest a point

    // The answer to the last question, which motion asks several times for each press. The text does not change while a
    // geometry is in use.
    bool answered;
    PrTextPosition answeredAt;
    PrTextStep answeredStep;
    PrTextLine answer;

    // The text's own lines, for text that the last layout does not show as it stands.
    bool hasOwnLines;
    PrTextGeometry ownLines;
};

// Returns true if the nodes show `text`, perhaps with more after it in the last.
bool showsText(const LayoutLines& lines) {
    for (uint32_t i = 0; i < lines.runCount; ++i) {
        uint32_t start = lines.runs[i].start;
        bool last = i + 1 == lines.runCount;
        uint32_t end = last ? uint32_t(lines.text.size) : lines.runs[i + 1].start;
        PrStringView shown = prLayoutNodeText(lines.tree, lines.runs[i].node);
        PrStringView part{lines.text.data + start, end - start};
        if (shown.size < part.size || (!last && shown.size != part.size))
            return false;
        if (PrStringView{shown.data, part.size} != part)
            return false;
    }
    return true;
}

// Returns the run that holds `at`. An offset where two runs meet is in the second, or in the first if it stands
// upstream.
uint32_t runHolding(const LayoutLines& lines, PrTextPosition at) {
    uint32_t run = 0;
    while (run + 1 < lines.runCount && lines.runs[run + 1].start <= at.offset)
        ++run;
    if (at.affinity == PrTextAffinity_Upstream && run > 0 && lines.runs[run].start == at.offset)
        --run;
    return run;
}

// Answers from the text's own lines, in the direction and writing mode that its node's style gives them.
bool answerFromText(LayoutLines& lines, PrTextPosition at, PrTextStep step, PrTextLine* out) {
    PrLayoutLineInfo info{};
    uint32_t run = runHolding(lines, at);
    prLayoutNodeLineInfo(lines.tree, lines.runs[run].node, at.offset - lines.runs[run].start, &info);
    if (!lines.hasOwnLines) {
        lines.ownLines = prTextGeometryFromText(lines.text, lines.flatNode, info.direction);
        lines.hasOwnLines = true;
    }
    if (!lines.ownLines.line(lines.ownLines.context, at, step, out))
        return false;
    out->flow = prLayoutTextFlow(info.writingMode);
    return true;
}

bool answerFromLayout(LayoutLines& lines, PrTextPosition at, PrTextStep step, PrTextLine* out) {
    PrLayoutTextPosition position{at.node, at.offset};
    if (lines.flat) {
        uint32_t run = runHolding(lines, at);
        position = PrLayoutTextPosition{lines.runs[run].node, at.offset - lines.runs[run].start};
    }
    PrLayoutLineInfo info{};
    PrLayoutLineStep layoutStep = PrLayoutLineStep_Same;
    if (step == PrTextStep_Next)
        layoutStep = PrLayoutLineStep_Next;
    else if (step == PrTextStep_Previous)
        layoutStep = PrLayoutLineStep_Previous;
    uint32_t capacity = lines.found.count;
    uint32_t count = prLayoutLineStops(lines.tree, lines.root, position, at.affinity, layoutStep, &lines.filter, &info,
        lines.found.data, capacity);
    if (count == 0)
        return false;
    if (count > capacity) {
        lines.found.resize(count);
        prLayoutLineStops(lines.tree, lines.root, position, at.affinity, layoutStep, &lines.filter, &info,
            lines.found.data, count);
    }
    lines.stops.clear();
    uint32_t startStop = 0;
    uint32_t endStop = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const PrLayoutLineStop& stop = lines.found.data[i];
        PrTextPosition place{stop.position.node, stop.position.offset, stop.affinity};
        if (lines.flat) {
            uint32_t run = 0;
            while (run < lines.runCount && lines.runs[run].node != stop.position.node)
                ++run;
            if (run == lines.runCount)
                continue;
            place.node = lines.flatNode;
            place.offset += lines.runs[run].start;
            // What a node shows after the flat text is not a place for a caret, so the text's last stop ends the line.
            if (place.offset > lines.text.size)
                continue;
        }
        // Where two runs meet, each has a stop at one place, which is one place for a caret, with the text after it.
        bool repeats = lines.stops.count != 0 && lines.stops.last().position.offset == place.offset &&
            lines.stops.last().position.node == place.node && lines.stops.last().along == stop.along;
        if (repeats) {
            lines.stops.last().position.affinity = PrTextAffinity_Downstream;
        } else {
            lines.stops.push(PrTextLineStop{place, stop.along});
        }
        uint32_t index = lines.stops.count - 1;
        if (i == info.startStop)
            startStop = index;
        if (i == info.endStop || (lines.flat && place.offset == lines.text.size))
            endStop = index;
    }
    if (lines.stops.count == 0)
        return false;
    *out = PrTextLine{
        .stops = lines.stops.data,
        .stopCount = lines.stops.count,
        .flow = prLayoutTextFlow(info.writingMode),
        .direction = info.direction,
        .startStop = startStop,
        .endStop = endStop,
        .bounds = prLayoutRectToPx(info.bounds),
    };
    return true;
}

bool layoutLinesLine(void* PR_NULLABLE context, PrTextPosition at, PrTextStep step, PrTextLine* out) {
    LayoutLines& lines = *static_cast<LayoutLines*>(context);
    if (lines.answered && lines.answeredStep == step && lines.answeredAt.node == at.node &&
            lines.answeredAt.offset == at.offset && lines.answeredAt.affinity == at.affinity) {
        *out = lines.answer;
        return true;
    }
    lines.answered = false;
    bool found = false;
    if (lines.flat && !showsText(lines)) {
        found = answerFromText(lines, at, step, out);
    } else {
        found = answerFromLayout(lines, at, step, out);
        // A node whose layout is out of date has no line, not even the one that the position is on.
        if (!found && lines.flat && !answerFromLayout(lines, at, PrTextStep_Same, out))
            found = answerFromText(lines, at, step, out);
    }
    if (found) {
        lines.answered = true;
        lines.answeredAt = at;
        lines.answeredStep = step;
        lines.answer = *out;
    }
    return found;
}

PrStringView layoutLinesText(void* PR_NULLABLE context, uint64_t node) {
    LayoutLines& lines = *static_cast<LayoutLines*>(context);
    return lines.flat ? lines.text : prLayoutNodeText(lines.tree, node);
}

uint64_t layoutLinesNodeStep(void* PR_NULLABLE context, uint64_t node, PrTextStep step, PrTextSeparation* separation) {
    LayoutLines& lines = *static_cast<LayoutLines*>(context);
    *separation = PrTextSeparation_None;
    if (lines.flat)
        return 0;
    bool contiguous = false;
    PrLayoutNode adjacent = kPrLayoutNodeNone;
    if (step == PrTextStep_Next)
        adjacent = prLayoutNodeTextNext(lines.tree, lines.root, node, &lines.filter, &contiguous);
    else
        adjacent = prLayoutNodeTextPrevious(lines.tree, lines.root, node, &lines.filter, &contiguous);
    *separation = contiguous ? PrTextSeparation_None : PrTextSeparation_Line;
    return adjacent;
}

int32_t layoutLinesNodeOrder(void* PR_NULLABLE context, uint64_t a, uint64_t b) {
    LayoutLines& lines = *static_cast<LayoutLines*>(context);
    return lines.flat ? 0 : prLayoutNodeOrder(lines.tree, a, b);
}

// Returns how far `point` lies from `line` across it, and along it.
void distanceTo(const PrTextLine& line, PrVec2 point, float* across, float* along) {
    auto outside = [](float v, float low, float high) { return v < low ? low - v : v > high ? v - high : 0.0f; };
    const PrRect& b = line.bounds;
    bool horizontal = line.flow == PrTextFlow_HorizontalTb;
    *across = horizontal ? outside(point.y, b.top, b.bottom) : outside(point.x, b.left, b.right);
    *along = horizontal ? outside(point.x, b.left, b.right) : outside(point.y, b.top, b.bottom);
}

// Keeps `line` as the answer to lineNear if it is nearer `point` than the one kept, at `nearestAcross` and
// `nearestAlong`.
void keepNearer(LayoutLines& lines, const PrTextLine& line, PrVec2 point, float* nearestAcross, float* nearestAlong,
        PrTextLine* out) {
    float across = 0;
    float along = 0;
    distanceTo(line, point, &across, &along);
    if (across > *nearestAcross || (across == *nearestAcross && along >= *nearestAlong))
        return;
    *nearestAcross = across;
    *nearestAlong = along;
    *out = line;
    lines.nearStops.clear();
    lines.nearStops.append(line.stops, line.stopCount);
    out->stops = lines.nearStops.data;
}

// Finds the nearest line of a layout tree's text through the position nearest the point, whose line is the one that
// holds it at either affinity, where a line wraps.
bool layoutNear(LayoutLines& lines, PrVec2 point, PrTextLine* out) {
    PrLayoutTextPosition position{};
    if (!prLayoutTextPositionFromPoint(lines.tree, lines.root, prLayoutVecFromPx(point), PrLayoutCoordinates_Layout,
            &lines.filter, &position))
        return false;
    float nearestAcross = kPrF32Infinity;
    float nearestAlong = kPrF32Infinity;
    bool found = false;
    const PrTextAffinity kAffinities[] = {PrTextAffinity_Downstream, PrTextAffinity_Upstream};
    for (PrTextAffinity affinity : kAffinities) {
        PrTextLine line{};
        if (!layoutLinesLine(&lines, PrTextPosition{position.node, position.offset, affinity}, PrTextStep_Same, &line) ||
                line.stopCount == 0)
            continue;
        keepNearer(lines, line, point, &nearestAcross, &nearestAlong, out);
        found = true;
    }
    return found;
}

// Finds the nearest line of flat text by walking its lines from the first, since what the text's own lines answer is
// not where the layout placed it.
bool flatNear(LayoutLines& lines, PrVec2 point, PrTextLine* out) {
    PrTextLine line{};
    if (!layoutLinesLine(&lines, PrTextPosition{lines.flatNode, 0, PrTextAffinity_Downstream}, PrTextStep_Same, &line))
        return false;
    float nearestAcross = kPrF32Infinity;
    float nearestAlong = kPrF32Infinity;
    for (;;) {
        keepNearer(lines, line, point, &nearestAcross, &nearestAlong, out);
        PrTextPosition on = line.stops[line.endStop].position;
        if (!layoutLinesLine(&lines, on, PrTextStep_Next, &line) || line.stopCount == 0)
            break;
    }
    return true;
}

bool layoutLinesNear(void* PR_NULLABLE context, PrVec2 point, PrTextLine* out) {
    LayoutLines& lines = *static_cast<LayoutLines*>(context);
    return lines.flat ? flatNear(lines, point, out) : layoutNear(lines, point, out);
}

void layoutLinesDestroy(void* PR_NULLABLE context) {
    LayoutLines* lines = static_cast<LayoutLines*>(context);
    if (lines->hasOwnLines)
        prTextGeometryReset(&lines->ownLines);
    lines->found.reset();
    lines->stops.reset();
    lines->nearStops.reset();
    prMemoryFree(lines);
}

PrTextGeometry geometryOf(LayoutLines* lines) {
    return PrTextGeometry{
        .context = lines,
        .line = layoutLinesLine,
        .nodeText = layoutLinesText,
        .nodeStep = layoutLinesNodeStep,
        .nodeOrder = layoutLinesNodeOrder,
        .lineNear = layoutLinesNear,
        .destroy = layoutLinesDestroy,
    };
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrTextFlow prLayoutTextFlow(PrLayoutWritingMode mode) {
    switch (mode) {
        case PrLayoutWritingMode_VerticalRl:
        case PrLayoutWritingMode_SidewaysRl: return PrTextFlow_VerticalRl;
        case PrLayoutWritingMode_VerticalLr: return PrTextFlow_VerticalLr;
        case PrLayoutWritingMode_SidewaysLr: return PrTextFlow_SidewaysLr;
        default: return PrTextFlow_HorizontalTb;
    }
}

PrTextGeometry prLayoutTextGeometry(PrLayoutTree* tree, PrLayoutNode root, const PrLayoutNodeFilter* PR_NULLABLE filter) {
    LayoutLines* lines = allocZeroed<LayoutLines>();
    lines->tree = tree;
    lines->root = root;
    if (filter != nullptr)
        lines->filter = *filter;
    return geometryOf(lines);
}

PrTextGeometry prLayoutTextGeometryFromText(PrLayoutTree* tree, PrLayoutNode node, PrStringView text) {
    LayoutLines* lines = allocZeroed<LayoutLines>();
    lines->tree = tree;
    lines->root = node;
    lines->flat = true;
    lines->text = text;
    lines->flatNode = node;
    lines->ownRun = PrLayoutTextRun{node, 0};
    lines->runs = &lines->ownRun;
    lines->runCount = 1;
    return geometryOf(lines);
}

PrTextGeometry prLayoutTextGeometryFromRuns(PrLayoutTree* tree, PrLayoutNode root, const PrLayoutTextRun* runs,
        uint32_t count, PrStringView text, uint64_t node) {
    PR_ASSERT(count != 0);
    LayoutLines* lines = allocZeroed<LayoutLines>();
    lines->tree = tree;
    lines->root = root;
    lines->flat = true;
    lines->text = text;
    lines->flatNode = node;
    lines->runs = runs;
    lines->runCount = count;
    return geometryOf(lines);
}
