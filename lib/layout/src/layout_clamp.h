// Line clamping: the content of a block container whose continue is collapse or discard, up to its clamp point
// (css-overflow-4/#line-clamp, css-overflow-4/#continue).
//
// css-overflow-4 - https://drafts.csswg.org/css-overflow-4/
//
// A block container whose continue is collapse is a line-clamp container, an independent block formatting context. Its
// clamp point is a clamp opportunity: its start, a point between two line boxes of an inline formatting context in its
// context, or a point between two in-flow block-level siblings in it. max-lines puts the clamp point at the first
// opportunity after its Nth line, and auto puts it at the last opportunity at which the container's automatic block
// size fits the block size that its style allows, whichever comes first. The content past the clamp point is not shown
// and does not size the container.
//
// A box whose continue is discard is a fragmentation container that captures region breaks
// (css-overflow-4/#valdef-continue-discard), and its content past the first is not rendered. A block container's first
// region break is its clamp point, which a forced region break between in-flow block-level siblings also puts there. A
// multi-column container's is where its content overflows its columns (layoutMulticolContent).
//
// The container is laid out at least twice, because the line that ends with the block overflow ellipsis is known only
// once the clamp point is, and the ellipsis changes where that line breaks. The first layout is the content's own,
// unclamped, which the caches hold, and finds the clamp point among the opportunities that its fragments give, where
// the flow placed them before alignment and relative positioning. The second lays out the content in one fragmentainer
// that ends at the clamp point, at which nothing else breaks it. It reuses what the clamp leaves as it was, and keeps
// no result of a box whose lines the clamp changed (LayoutState::readsClamp). The line just before the clamp point, if
// nothing in flow comes between them, ends with the block overflow ellipsis of its block container
// (css-overflow-4/#block-ellipsis), and a text-wrap-style that rebreaks lines rebreaks those that remain
// (css-overflow-4/#continue). If that makes the content outgrow the block size that its style allows, the clamp point
// is found again in that layout.
//
// The clamp point is found with the lines that text-wrap-style: balance would break broken as stable breaks them, and
// only the lines up to it are balanced (css-overflow-4/#continue). If the first layout holds balanced lines
// (LayoutFragmentFlag_Balanced), the clamp point is found in a layout that breaks them as stable instead
// (LayoutClamp::stable), which reuses no result laid out in the context, since those may hold balanced lines. A
// container with no balanced lines pays nothing for this.

#pragma once

#include "layout/src/layout_flow.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns true if the block container styled by `box` clamps its content: its continue is collapse, which makes it a
// line-clamp container, or discard, which cuts its content at the same point.
inline bool layoutClamps(const PrLayoutBoxStyle& box) {
    return box.continueMode != PrLayoutContinue_Normal;
}

// A line of a block formatting context: its block offset, and the block container whose inline formatting context holds
// it.
struct LayoutClampLine {
    PrLayoutUnit offset;
    LayoutNodeIndex container;
};

// Returns the line that `content`, the content of the block formatting context of `root` laid out in `containing` in
// `outer`, ends with, through the ends of the block boxes around it, with its block offset from the block-start edge of
// `content`, or an offset of kLayoutOffsetNone if it ends with anything else.
LayoutClampLine layoutLastLine(const LayoutState& state, LayoutNodeIndex root, const LayoutFragment* content,
    const LayoutSpace& containing, LayoutOuterMode outer);

// Appends, to the children from `mark` that hold the content of the block container `box` up to a clamp point, a
// placeholder at `at` in `mode` for each box out of flow in it whose placeholder the content past the clamp point would
// have held. Such a box shows unless a box past the clamp point holds it (css-overflow-4/#line-clamp-containers): these
// are the boxes that `box` holds, and if `outside`, those that a box around it holds.
void layoutPlaceClampedOutOfFlow(LayoutState& state, LayoutNodeIndex box, uint32_t mark, LayoutLogicalOffset at,
    LayoutMode mode, bool outside);

// Lays out the content of the block container that `input` describes, whose style clamps (layoutClamps), as
// layoutFlowContent does, up to its clamp point. The container establishes an independent formatting context.
LayoutFlowOutcome layoutClampedFlowContent(LayoutState& state, const LayoutFlowInput& input);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
