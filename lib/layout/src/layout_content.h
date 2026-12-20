// Content: what the shell of a block-level box gives the algorithm that lays out the box's content, and what the
// algorithm gives back.
//
// css-display-4 - https://drafts.csswg.org/css-display-4/
// css-sizing-3 - https://drafts.csswg.org/css-sizing-3/
//
// Every block-level box has a shell (layout_block.h): its edges, its inline size, the block size that its style or its
// container decides, its content box, the clamp of a block size that its content decides, its fragment, the boxes out
// of flow that it holds, its overflow, and the baselines that it exports. Its content is laid out by one algorithm,
// which LayoutChildren names: flow (layout_flow.h), flex (layout_flex.h), grid (layout_grid.h) or table
// (layout_table.h). Flex and grid containers establish independent formatting contexts, and their algorithms take the
// protocol in this file. Flow takes its own, because a block container in its parent's context finds its position
// through its content. A table takes its own, because its wrapper box has no edges and holds its captions.

#pragma once

#include "layout/src/layout_space.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The block axis of a box's border box, as its own style and its container give it before its content is laid out.
struct LayoutBlockAxis {
    PrLayoutUnit size;              // negative if the content decides it
    PrLayoutUnit edges;             // the block-axis padding and borders, and the room for scrollbars

    // The room for a scroll container's scrollbars in `edges`, which a size or limit that its style gives holds in its
    // content box instead (shellOf).
    PrLayoutUnit gutters;
    PrLayoutUnit stretch;           // the stretch-fit size, or negative if indefinite

    // The block-start border and padding that a fragment after a break leaves out. The size and limits of the box are
    // those of the whole box less these, so that its size less `edges` is the whole box's content size.
    PrLayoutUnit dropped;

    bool growsToContent;            // true if the size comes from an aspect ratio, and the content may exceed it

    // True if the box has size containment in its block axis, so that `contained` is the size of its content box that
    // its content has in place of its own (css-contain-2/#containment-size). `containedSize` is true if `size` comes
    // from it, though the box's block size is still automatic for the collapse of margins through it.
    bool contains;
    bool containedSize;
    PrLayoutUnit contained;
};

// Returns what is left of `size`, a block size or limit of a box with the style `box` and the axis `axis`, for its
// fragment after the break `resume`, or `size` for its first. A size of the border box spreads over the border boxes of
// the box's fragments, and one of the content box over their content boxes, so that edges that each fragment clones
// take room in each (css-break-4/#break-decoration).
inline PrLayoutUnit layoutBlockLeft(const LayoutBlockAxis& axis, const PrLayoutBoxStyle& box, PrLayoutUnit size,
        const LayoutBreakToken* PR_NULLABLE resume) {
    if (resume == nullptr)
        return size;
    if (box.boxSizing == PrLayoutBoxSizing_BorderBox)
        return size + axis.dropped - resume->consumed;
    return size - resume->consumedContent;
}

// What a layout of a box's content is for. A layout either builds the fragments of the content, or solves the content
// alone for a measurement of the box, to find its size and baselines or its size alone. Only flex and grid containers
// are solved alone.
enum {
    LayoutContentGoal_Build,
    LayoutContentGoal_Baselines,
    LayoutContentGoal_Size,
};
typedef uint8_t LayoutContentGoal;

// How a box whose block size is a calc-size() based on a keyword makes its block size from the block size that its
// content decides (css-values-5/#calc-size): its block size, the padding and borders that box-sizing counts across the
// block axis, the room for scrollbars that its content box holds, and the base of its percentages. A box whose block
// size is any other length takes the size that its content decides.
struct LayoutContentSizing {
    PrLayoutLength length;
    PrLayoutUnit edges;
    PrLayoutUnit gutters;
    PrLayoutUnit base;
};

// What the shell of a box that establishes an independent formatting context gives the layout of its content. `content`
// is the box's content box, which is the space that the content is laid out in. Its percentages resolve against its
// block size if that size is definite. `blockSize` is the block size if the box's style or request decides it.
// Otherwise `sizing` makes the block size that the content decides into the box's (layoutContentSized), which
// `minBlock` and `maxBlock` then limit.
struct LayoutContentInput {
    const LayoutSpace* content;
    LayoutLogicalOffset origin;             // the start corner of the content box in the box's border box
    PrLayoutUnit padding[LayoutSide_Count]; // the box's padding, by LayoutSide in its own mode
    PrLayoutUnit blockSize;                 // of the content box; negative if the content decides it
    PrLayoutUnit minBlock;                  // of the content box; zero if there is none
    PrLayoutUnit maxBlock;                  // negative if there is none
    LayoutContentSizing sizing;
    bool scrolls;                           // true for a scroll container, whose scrollable overflow holds the item
                                            // margin boxes
    LayoutContentGoal goal;

    // What a parent grid gives the box as a subgrid, from the box's space (LayoutSpace::extras), or null.
    const LayoutSubgridSpace* PR_NULLABLE subgrid;
};

// What the content of a box that establishes an independent formatting context gives its shell: the block size of the
// content, before the box's limits clamp it, and the box's first and last baselines, measured from the block-start edge
// of its content box. A baseline comes from the fragment of an item if the content was built, and from the measurement
// of an item if it was solved for its baselines. There are no baselines if it was solved for its size alone.
struct LayoutContentOutcome {
    PrLayoutUnit contentBlock;
    LayoutBaseline first;
    LayoutBaseline last;

    // The bounds of the margin boxes of the items in the content box, measured from its start corner, if the items were
    // built in a scroll container. The box's scrollable overflow holds them (css-overflow-3/#scrollable-overflow). Both
    // are zero if there are no items or the box does not scroll.
    LayoutLogicalOffset itemsStart;
    LayoutLogicalOffset itemsEnd;
};

} // namespace pr_impl

PR_ASSUME_NONNULL_END
