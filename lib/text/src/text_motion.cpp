#include "pr/text_motion.h"

#include "pr/float.h"
#include "pr/text_unit.h"

#include "text/src/text_geometry.h"

namespace pr_impl {

namespace {

// Returns where a motion in the order of the text takes `at`: by cluster, or by word if `word` is true. Past the end of
// a paragraph, a cluster motion stands at the start of the next, as a word motion continues into it.
PrTextPosition moveLogical(const PrTextGeometry& g, PrTextPosition at, bool forward, bool word) {
    for (;;) {
        TextJoinedParagraph paragraph{};
        paragraph.gather(g, at.node);
        PrStringView text = paragraph.text;
        uint32_t flat = paragraph.flatten(at);
        bool atEnd = forward ? flat >= text.size : flat == 0;
        if (!atEnd) {
            uint32_t to;
            if (word)
                to = forward ? prTextWordAfter(text, flat) : prTextWordBefore(text, flat);
            else
                to = forward ? prTextClusterAfter(text, flat) : prTextClusterBefore(text, flat);
            PrTextPosition moved = paragraph.position(to, forward);
            paragraph.reset();
            return moved;
        }
        uint64_t edge = paragraph.pieces.data[forward ? paragraph.pieces.count - 1 : 0].node;
        paragraph.reset();
        PrTextSeparation separation = PrTextSeparation_None;
        PrTextStep step = forward ? PrTextStep_Next : PrTextStep_Previous;
        uint64_t node = textNodeStep(g, edge, step, &separation);
        if (node == 0)
            return at;
        uint32_t offset = forward ? 0 : uint32_t(g.nodeText(g.context, node).size);
        at = PrTextPosition{node, offset, PrTextAffinity_Downstream};
        if (!word)
            return at;
    }
}

// Writes which sides of its offset `at` has a place on, on its line. An offset has both at a change of direction.
void sidesOf(const PrTextLine& line, PrTextPosition at, bool* upstream, bool* downstream) {
    *upstream = false;
    *downstream = false;
    for (uint32_t i = 0; i < line.stopCount; ++i) {
        PrTextPosition p = line.stops[i].position;
        if (textSameOffset(p, at)) {
            *upstream = *upstream || p.affinity == PrTextAffinity_Upstream;
            *downstream = *downstream || p.affinity == PrTextAffinity_Downstream;
        }
    }
}

// Returns `at` standing on `preferred` if its line gives it a place on both sides, or on the side that it has.
PrTextPosition settled(const PrTextGeometry& g, PrTextPosition at, PrTextAffinity preferred) {
    PrTextLine line{};
    at.affinity = PrTextAffinity_Downstream;
    if (!g.line(g.context, at, PrTextStep_Same, &line))
        return at;
    bool upstream = false;
    bool downstream = false;
    sidesOf(line, at, &upstream, &downstream);
    if (upstream && downstream)
        at.affinity = preferred;
    else if (upstream)
        at.affinity = PrTextAffinity_Upstream;
    return at;
}

// Returns where a logical motion that stops at a change of direction takes `at`. It arrives on the side of the text
// that it came through, and the next press crosses to the other side.
PrTextPosition moveStops(const PrTextGeometry& g, PrTextPosition at, bool forward) {
    PrTextAffinity arriving = forward ? PrTextAffinity_Upstream : PrTextAffinity_Downstream;
    PrTextLine line{};
    if (at.affinity == arriving && g.line(g.context, at, PrTextStep_Same, &line)) {
        bool upstream = false;
        bool downstream = false;
        sidesOf(line, at, &upstream, &downstream);
        if (upstream && downstream) {
            at.affinity = forward ? PrTextAffinity_Downstream : PrTextAffinity_Upstream;
            return at;
        }
    }
    return settled(g, moveLogical(g, at, forward, false), arriving);
}

// Returns where a visual motion takes `at`: to the next place along the line that differs from its own, or onto the
// line that continues the text past the end of the line.
PrTextPosition moveVisual(const PrTextGeometry& g, PrTextPosition at, bool right) {
    PrTextLine line{};
    if (!g.line(g.context, at, PrTextStep_Same, &line) || line.stopCount == 0)
        return at;
    uint32_t i = textStopIndex(line, at);
    float along = line.stops[i].along;
    int32_t step = right ? 1 : -1;
    for (int32_t j = int32_t(i) + step; j >= 0 && j < int32_t(line.stopCount); j += step) {
        if (line.stops[j].along != along)
            return line.stops[j].position;
    }
    bool ltr = line.direction != PrTextDirection_Rtl;
    bool forward = right == ltr;
    PrTextLine onto{};
    PrTextStep adjacent = forward ? PrTextStep_Next : PrTextStep_Previous;
    if (!g.line(g.context, at, adjacent, &onto) || onto.stopCount == 0)
        return at;
    // A line of a paragraph is entered at the end where its text continues the line left behind.
    bool fromLeft = forward == (onto.direction != PrTextDirection_Rtl);
    int32_t inward = fromLeft ? 1 : -1;
    int32_t j = fromLeft ? 0 : int32_t(onto.stopCount) - 1;
    // A soft wrap gives one offset a place on each line, and a press moves past the offset.
    if (textSameOffset(onto.stops[j].position, at)) {
        float edge = onto.stops[j].along;
        for (int32_t k = j + inward; k >= 0 && k < int32_t(onto.stopCount); k += inward) {
            if (onto.stops[k].along != edge)
                return onto.stops[k].position;
        }
    }
    return onto.stops[j].position;
}

// Returns where a motion between lines takes `at`, keeping the goal, or the edge of the text if there is no such line.
PrTextPosition moveBetweenLines(const PrTextGeometry& g, PrTextPosition at, bool next, float* goal, bool* hasGoal) {
    PrTextLine line{};
    if (!g.line(g.context, at, PrTextStep_Same, &line) || line.stopCount == 0)
        return textEdge(g, at, next);
    if (!*hasGoal) {
        *goal = line.stops[textStopIndex(line, at)].along;
        *hasGoal = true;
    }
    PrTextLine onto{};
    PrTextStep step = next ? PrTextStep_Next : PrTextStep_Previous;
    if (!g.line(g.context, at, step, &onto) || onto.stopCount == 0)
        return textEdge(g, at, next);
    uint32_t best = 0;
    float nearest = kPrF32Infinity;
    for (uint32_t i = 0; i < onto.stopCount; ++i) {
        float distance = prF32Abs(onto.stops[i].along - *goal);
        if (distance < nearest) {
            nearest = distance;
            best = i;
        }
    }
    return onto.stops[best].position;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrTextPosition prTextMotionMove(const PrTextGeometry* geometry, PrTextPosition at, PrTextMotion motion, float* goal,
        bool* hasGoal) {
    const PrTextGeometry& g = *geometry;
    PrTextLine line{};
    if (!g.line(g.context, at, PrTextStep_Same, &line) || line.stopCount == 0) {
        // The geometry has no line here, because the text is not shown as it stands. The text's own paragraphs still
        // move the caret. Its node has text, so these lines always answer.
        PrTextGeometry lines = prTextGeometryFromText(g.nodeText(g.context, at.node), at.node, PrTextDirection_Ltr);
        PrTextPosition moved = prTextMotionMove(&lines, at, motion, goal, hasGoal);
        prTextGeometryReset(&lines);
        return moved;
    }
    bool rtl = line.direction == PrTextDirection_Rtl;
    switch (motion) {
        case PrTextMotion_Left: return moveVisual(g, at, false);
        case PrTextMotion_Right: return moveVisual(g, at, true);
        // A logical motion leaves a caret at a change of direction on the side of the text before it, wherever it came
        // from, so that a caret stands in one place for each offset.
        case PrTextMotion_ClusterBefore: return settled(g, moveLogical(g, at, false, false), PrTextAffinity_Upstream);
        case PrTextMotion_ClusterAfter: return settled(g, moveLogical(g, at, true, false), PrTextAffinity_Upstream);
        case PrTextMotion_StopBefore: return moveStops(g, at, false);
        case PrTextMotion_StopAfter: return moveStops(g, at, true);
        case PrTextMotion_WordLeft: return settled(g, moveLogical(g, at, rtl, true), PrTextAffinity_Upstream);
        case PrTextMotion_WordRight: return settled(g, moveLogical(g, at, !rtl, true), PrTextAffinity_Upstream);
        case PrTextMotion_WordBefore: return settled(g, moveLogical(g, at, false, true), PrTextAffinity_Upstream);
        case PrTextMotion_WordAfter: return settled(g, moveLogical(g, at, true, true), PrTextAffinity_Upstream);
        case PrTextMotion_LineLeft:
        case PrTextMotion_LineRight:
        case PrTextMotion_LineStart:
        case PrTextMotion_LineEnd: {
            bool end = motion == PrTextMotion_LineEnd || (motion == PrTextMotion_LineRight && !rtl) ||
                (motion == PrTextMotion_LineLeft && rtl);
            return line.stops[end ? line.endStop : line.startStop].position;
        }
        case PrTextMotion_LinePrevious: return moveBetweenLines(g, at, false, goal, hasGoal);
        case PrTextMotion_LineNext: return moveBetweenLines(g, at, true, goal, hasGoal);
        case PrTextMotion_TextStart: return textEdge(g, at, false);
        case PrTextMotion_TextEnd: return textEdge(g, at, true);
        default: return at;
    }
}
