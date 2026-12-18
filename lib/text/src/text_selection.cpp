#include "pr/text_selection.h"

#include "text/src/text_geometry.h"

namespace pr_impl {

namespace {

// An end of a selection that holds text.
enum {
    SelectionEnd_None,
    SelectionEnd_Start,
    SelectionEnd_End,
};
typedef uint8_t SelectionEnd;

// Returns the end of a selection that holds text that a collapsing `motion` goes toward, in a paragraph of `direction`,
// or None for a motion that goes from the focus.
SelectionEnd collapseEnd(PrTextMotion motion, PrTextDirection direction) {
    bool rtl = direction == PrTextDirection_Rtl;
    switch (motion) {
        case PrTextMotion_Left: return rtl ? SelectionEnd_End : SelectionEnd_Start;
        case PrTextMotion_Right: return rtl ? SelectionEnd_Start : SelectionEnd_End;
        case PrTextMotion_ClusterBefore:
        case PrTextMotion_StopBefore:
        case PrTextMotion_LinePrevious: return SelectionEnd_Start;
        case PrTextMotion_ClusterAfter:
        case PrTextMotion_StopAfter:
        case PrTextMotion_LineNext: return SelectionEnd_End;
        default: return SelectionEnd_None;
    }
}

// Returns the selection of the bytes from `low` to `high` of the paragraph's text.
PrTextSelection paragraphSpan(const TextJoinedParagraph& paragraph, uint32_t low, uint32_t high) {
    return PrTextSelection{.anchor = paragraph.position(low, false), .focus = paragraph.position(high, true)};
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

bool prTextSelectionIsCollapsed(PrTextSelection selection) {
    return textSameOffset(selection.anchor, selection.focus);
}

void prTextSelectionRange(const PrTextGeometry* geometry, PrTextSelection selection, PrTextPosition* start,
        PrTextPosition* end) {
    bool forward = prTextPositionCompare(geometry, selection.anchor, selection.focus) <= 0;
    *start = forward ? selection.anchor : selection.focus;
    *end = forward ? selection.focus : selection.anchor;
}

PrTextSelection prTextSelectionMove(const PrTextGeometry* geometry, PrTextSelection selection, PrTextMotion motion,
        PrTextSelectionMove kind) {
    const PrTextGeometry& g = *geometry;
    PrTextPosition at = selection.focus;
    bool extend = kind == PrTextSelectionMove_Extend;
    PrTextLine line{};
    PrTextDirection direction = PrTextDirection_Ltr;
    if (g.line(g.context, at, PrTextStep_Same, &line))
        direction = line.direction;
    SelectionEnd end = collapseEnd(motion, direction);
    bool collapses = !extend && !prTextSelectionIsCollapsed(selection) && end != SelectionEnd_None;
    bool between = motion == PrTextMotion_LinePrevious || motion == PrTextMotion_LineNext;
    if (collapses) {
        PrTextPosition low{};
        PrTextPosition high{};
        prTextSelectionRange(geometry, selection, &low, &high);
        PrTextPosition collapsed = end == SelectionEnd_Start ? low : high;
        collapsed.affinity = PrTextAffinity_Downstream;
        if (!between)
            return PrTextSelection{.anchor = collapsed, .focus = collapsed};
        at = collapsed;
    }
    float goal = selection.goal;
    bool hasGoal = between && selection.hasGoal && !collapses;
    PrTextPosition moved = prTextMotionMove(geometry, at, motion, &goal, &hasGoal);
    return PrTextSelection{
        .anchor = extend ? selection.anchor : moved,
        .focus = moved,
        .goal = hasGoal ? goal : 0,
        .hasGoal = hasGoal,
    };
}

PrTextSelection prTextSelectionAround(const PrTextGeometry* geometry, PrTextPosition at, PrTextUnit unit) {
    const PrTextGeometry& g = *geometry;
    switch (unit) {
        case PrTextUnit_Character: return PrTextSelection{.anchor = at, .focus = at};
        case PrTextUnit_All: return PrTextSelection{.anchor = textEdge(g, at, false), .focus = textEdge(g, at, true)};
        case PrTextUnit_Line: {
            PrTextLine line{};
            if (g.line(g.context, at, PrTextStep_Same, &line) && line.stopCount != 0)
                return PrTextSelection{
                    .anchor = line.stops[line.startStop].position,
                    .focus = line.stops[line.endStop].position,
                };
            break;
        }
        default: break;
    }
    TextJoinedParagraph paragraph{};
    paragraph.gather(g, at.node);
    uint32_t low = 0;
    uint32_t high = 0;
    PrTextUnit within = unit == PrTextUnit_Word ? PrTextUnit_Word : PrTextUnit_Paragraph;
    prTextUnitAround(paragraph.text, paragraph.flatten(at), within, &low, &high);
    PrTextSelection selection = paragraphSpan(paragraph, low, high);
    paragraph.reset();
    return selection;
}

bool prTextSelectionAtPoint(const PrTextGeometry* geometry, PrVec2 point, PrTextUnit unit, PrTextSelection* out) {
    TextHit hit{};
    if (!textHit(*geometry, point, &hit))
        return false;
    if (unit == PrTextUnit_Character)
        *out = PrTextSelection{.anchor = hit.caret, .focus = hit.caret};
    else
        *out = prTextSelectionAround(geometry, hit.character, unit);
    return true;
}

bool prTextSelectionExtendToPoint(const PrTextGeometry* geometry, PrTextSelection initial, PrVec2 point,
        PrTextUnit unit, PrTextSelection* out) {
    PrTextSelection reached{};
    if (!prTextSelectionAtPoint(geometry, point, unit, &reached))
        return false;
    PrTextPosition initialStart{};
    PrTextPosition initialEnd{};
    prTextSelectionRange(geometry, initial, &initialStart, &initialEnd);
    PrTextPosition reachedStart{};
    PrTextPosition reachedEnd{};
    prTextSelectionRange(geometry, reached, &reachedStart, &reachedEnd);
    if (prTextPositionCompare(geometry, reachedStart, initialStart) < 0) {
        *out = PrTextSelection{.anchor = initialEnd, .focus = reachedStart};
        return true;
    }
    bool past = prTextPositionCompare(geometry, reachedEnd, initialEnd) > 0;
    *out = PrTextSelection{.anchor = initialStart, .focus = past ? reachedEnd : initialEnd};
    return true;
}
