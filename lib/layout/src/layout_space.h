// Layout's protocol: what a box is laid out and measured in, what it gives back, and what every step of a layout reads.
//
// CSS2 - https://drafts.csswg.org/css2/
// css-align-3 - https://drafts.csswg.org/css-align-3/
// css-sizing-3 - https://drafts.csswg.org/css-sizing-3/
//
// Layout runs in logical terms, with an inline axis along lines and a block axis across them, and writes physical
// fragments. A box lays out in the writing mode of its containing block's space, and its content lays out in the box's
// own writing mode. Its children are placed at logical offsets, which become physical offsets when its fragment is made
// (layout_fragment.h).

#pragma once

#include "pr/hash_index.h"
#include "pr/raw_array.h"
#include "pr/text.h"

#include "layout/src/layout_cache.h"
#include "layout/src/layout_exclusion.h"
#include "layout/src/layout_fragment.h"
#include "layout/src/layout_fragmentation.h"
#include "layout/src/layout_logical.h"
#include "layout/src/layout_margin.h"
#include "layout/src/layout_style.h"
#include "layout/src/layout_tree.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct LayoutFlexScratch;
struct LayoutGridScratch;
struct LayoutInlineScratch;
struct LayoutTableScratch;
struct LayoutBandsMemo;
struct LayoutInlineShaping;
struct LayoutShapingScratch;

// ---------------------------------------------------------------------------------------------------------------------
// Spaces

// The position of a box in flow in a block formatting context that it does not establish (CSS2/#block-formatting): its
// containing block among the context's floats, which its layout adds to, and the margins before it, which its own
// margins join.
struct LayoutBfc {
    LayoutContainingBlock containing;
    LayoutMarginChain chain;
};

// What a container asks of a box's size in one of the box's own axes. A box in flow sizes itself by its style. A flex
// container decides an item's sizes, or asks for the size of its content.
enum {
    LayoutRequestKind_Own,          // the box sizes itself by its style, as in flow
    LayoutRequestKind_Fixed,        // the border-box size its container decides; its preferred size and limits unread
    LayoutRequestKind_Content,      // block axis only: its content's size, its preferred size and limits unread
};
typedef uint8_t LayoutRequestKind;

// A request in one of a box's own axes.
struct LayoutRequest {
    PrLayoutUnit size;              // Fixed: the border-box size
    LayoutRequestKind kind;
    bool definite;                  // Fixed: true if the content's percentages resolve against the size
};

// Returns true if two requests are the same.
inline bool layoutRequestEquals(const LayoutRequest& a, const LayoutRequest& b) {
    return a.kind == b.kind && (a.kind != LayoutRequestKind_Fixed || (a.size == b.size && a.definite == b.definite));
}

// What a flex container asks of an item's sizes, in the item's own axes. A box whose inline size is Fixed shares no
// auto margins: its container resolves them.
struct LayoutRequests {
    LayoutRequest inlineAxis;
    LayoutRequest blockAxis;
};

// Returns true if two sets of requests are the same.
inline bool layoutRequestsEqual(const LayoutRequests& a, const LayoutRequests& b) {
    return layoutRequestEquals(a.inlineAxis, b.inlineAxis) && layoutRequestEquals(a.blockAxis, b.blockAxis);
}

// Returns what `requests` asks in the box's inline axis, or in its block axis. Returns Own if there are no requests, as
// for a box that is not a flex item and sizes itself by its style.
inline LayoutRequest layoutInlineRequest(const LayoutRequests* PR_NULLABLE requests) {
    return requests != nullptr ? requests->inlineAxis : LayoutRequest{};
}
inline LayoutRequest layoutBlockRequest(const LayoutRequests* PR_NULLABLE requests) {
    return requests != nullptr ? requests->blockAxis : LayoutRequest{};
}

// A named grid area along one axis: the `-start` and `-end` names that it gives the lines at its edges, and those lines
// (css-grid-1/#implicit-named-lines). In what a parent grid gives a subgrid, the lines are clamped to the subgrid's
// lines and numbered from 0 at its first line, so that `first` exceeds `last` if the subgrid runs opposite to its
// parent (css-grid-2/#subgrid-area-inheritance).
struct LayoutGridAreaLines {
    PrLayoutName start;
    PrLayoutName end;
    uint32_t first;
    uint32_t last;
};

// What a parent grid gives a subgrid along one of the subgrid's own axes (css-grid-2/#subgrids). `trackCount` is zero
// if the axis is not subgridded.
struct LayoutSubgridAxis {
    uint32_t trackCount;            // the number of the parent's tracks that the subgrid spans: its explicit grid
    uint32_t nameCount;
    uint32_t areaCount;

    // The explicitly-assigned names of the parent's lines that the subgrid spans, and the parent's named areas that
    // overlap it, with lines numbered from 0 at the subgrid's first line (css-grid-2/#subgrid-line-name-inheritance).
    const PrLayoutGridLineName* PR_NULLABLE names;
    const LayoutGridAreaLines* PR_NULLABLE areas;

    // The start and end edges of each of the `trackCount` tracks, from the start edge of the subgrid's content box
    // along the axis, or null if the parent has not yet placed its tracks.
    const PrLayoutUnit* PR_NULLABLE starts;
    const PrLayoutUnit* PR_NULLABLE ends;

    // The extents of the baseline-sharing groups of the parent's rows that the subgrid spans, which the subgrid's items
    // join, `trackCount` of each: the distance from each row's start to the baseline of its first-baseline group, and
    // from the baseline of its last-baseline group to the row's end, or zero if the row has no such group. They are
    // null along the columns, or if the parent gives none.
    const PrLayoutUnit* PR_NULLABLE firstBaselines;
    const PrLayoutUnit* PR_NULLABLE lastBaselines;

    // The gap between the tracks, which is the gap of the nearest grid along the axis that is not a subgrid, and the
    // gutter between the parent's items, which a subgrid whose gap is normal keeps. Half the difference between the
    // subgrid's gutter and the gap is an extra margin of the subgrid's items at each inner line
    // (css-grid-2/#subgrid-gaps).
    PrLayoutUnit gap;
    PrLayoutUnit gutter;

    // The extra margins of the subgrid's items at the start and end edges of the axis: the subgrid's margin, border and
    // padding at that edge, plus the extra margin that the subgrid has there as an item of the parent
    // (css-grid-2/#subgrid-margins).
    PrLayoutUnit outerStart;
    PrLayoutUnit outerEnd;
};

// What a parent grid gives a subgrid that it lays out (LayoutSpace::extras), by the subgrid's own axes, whose columns
// run along its inline axis. A cached result is keyed on `key`, a hash of the rest, which is never zero.
struct LayoutSubgridSpace {
    LayoutSubgridAxis axes[PrLayoutGridAxis_Count];
    uint64_t key;
};

// What a box is laid out in, stated in the box's own axes. Every size that the box sizes itself by is in its own inline
// and block axes, whatever its containing block's axes are, and what its parent places it by is in the containing
// block's axes. For a box in its containing block's flow, the bases equal `containing`. An orthogonal flow root has
// them crossed (orthogonalSpace in layout_block.cpp), and so may a box out of flow (layoutAbsolute).
struct LayoutSpace {
    LayoutMode mode;         // the containing block's mode, which the margins, insets and placement are in

    // What an auto size is in each of the box's axes.
    LayoutAutoSize autoInline;
    LayoutAutoSize autoBlock;

    // What an auto inline size fills, along with auto inline margins if the box is in its containing block's flow: the
    // containing block's content inline size, or the space beside the floats in which a box that avoids them is placed.
    PrLayoutUnit available;

    PrLayoutUnit percentInline;     // what the box's inline-axis size percentages resolve against
    PrLayoutUnit percentBlock;      // what its block-axis size percentages resolve against; negative if indefinite

    // The containing block's content inline and block sizes, in its own axes, each negative if indefinite. The box's
    // margins and padding resolve against the inline size, as does its inline size, and each inset resolves against the
    // size of its own axis.
    LayoutLogicalSize containing;

    // The most that an orthogonal flow root in the containing block fills if the containing block's block size is
    // indefinite: its inner max block size, floored by its inner min block size, or negative if it has no fixed max.
    PrLayoutUnit blockLimit;

    // The physical extent that an orthogonal flow root below takes if its containing block's block size is indefinite
    // and `blockLimit` does not bound it: the nearest scroll container's fallback, or the initial containing block's
    // size (css-writing-modes-4/#orthogonal-auto). A result reports reading it (LayoutResult::readsFallback).
    PrLayoutVec fallback;

    // For a box out of flow, the margin box block size that a stretch-fit block size fills, which is the size of its
    // inset-modified containing block and is never indefinite.
    PrLayoutUnit stretchBlock;

    const LayoutBfc* PR_NULLABLE bfc;   // set if it is in flow in a context it does not establish

    // The outside markers that the box's first line holds (PrLayoutDisplay_Marker): the extent of their margin boxes
    // about the alphabetic baseline, or empty for none.
    LayoutLineExtent marker;

    // What a fragmentation context gives the box, or null outside one. It stays valid during the call that receives the
    // space. A cached result is never laid out with it: one that a fragmentainer does not break is the result of an
    // unfragmented layout.
    const LayoutFragmentation* PR_NULLABLE fragmentation;

    // What the box's parent gives it beyond its size requests, by kind: a table's inputs to a table cell, a math
    // parent's stretch size constraint for an embellished operator, or a parent grid's inputs to a subgrid. Only the
    // box reads them, and the spaces of its children do not carry them. They stay valid during the call that receives
    // the space. A cached result is keyed on them (layoutSpaceExtrasKey). Code reads them through accessors that check
    // the kind (layoutSpaceCell).
    LayoutSpaceExtras extrasKind;
    union {
        const LayoutCellSpace* cell;
        const LayoutMathStretch* stretch;
        const LayoutSubgridSpace* subgrid;
    } extras;
};

// A box's space is copied for each child, so it is kept small.
PR_SIZE_AUDIT(LayoutSpace, 80);

// Return the inputs of `space` of each kind, or null if it holds none of that kind (LayoutSpace::extras).
inline const LayoutCellSpace* PR_NULLABLE layoutSpaceCell(const LayoutSpace& space) {
    return space.extrasKind == LayoutSpaceExtras_Cell ? space.extras.cell : nullptr;
}
inline const LayoutMathStretch* PR_NULLABLE layoutSpaceStretch(const LayoutSpace& space) {
    return space.extrasKind == LayoutSpaceExtras_Stretch ? space.extras.stretch : nullptr;
}
inline const LayoutSubgridSpace* PR_NULLABLE layoutSpaceSubgrid(const LayoutSpace& space) {
    return space.extrasKind == LayoutSpaceExtras_Subgrid ? space.extras.subgrid : nullptr;
}

// Set the inputs of `space` beyond its size requests to `cell`, `stretch` or `subgrid`, or to none if it is null.
inline void layoutSpaceSetCell(LayoutSpace& space, const LayoutCellSpace* PR_NULLABLE cell) {
    space.extrasKind = cell != nullptr ? LayoutSpaceExtras_Cell : LayoutSpaceExtras_None;
    space.extras.cell = cell;
}
inline void layoutSpaceSetStretch(LayoutSpace& space, const LayoutMathStretch* PR_NULLABLE stretch) {
    space.extrasKind = stretch != nullptr ? LayoutSpaceExtras_Stretch : LayoutSpaceExtras_None;
    space.extras.stretch = stretch;
}
inline void layoutSpaceSetSubgrid(LayoutSpace& space, const LayoutSubgridSpace* PR_NULLABLE subgrid) {
    space.extrasKind = subgrid != nullptr ? LayoutSpaceExtras_Subgrid : LayoutSpaceExtras_None;
    space.extras.subgrid = subgrid;
}

// Returns the key that a result laid out with the subgrid inputs `subgrid` is cached by, or zero for none.
inline uint64_t layoutSubgridKey(const LayoutSubgridSpace* PR_NULLABLE subgrid) {
    return subgrid != nullptr ? subgrid->key : 0;
}

// Returns the inputs of `space` beyond its size requests, held by value.
inline LayoutSpaceExtrasKey layoutSpaceExtrasKey(const LayoutSpace& space) {
    LayoutSpaceExtrasKey key{};
    key.kind = space.extrasKind;
    switch (space.extrasKind) {
        case LayoutSpaceExtras_Cell: key.cell = *space.extras.cell; break;
        case LayoutSpaceExtras_Stretch: key.stretch = *space.extras.stretch; break;
        case LayoutSpaceExtras_Subgrid: key.subgrid = space.extras.subgrid->key; break;
        default: break;
    }
    return key;
}

// Returns true if `key` holds the same inputs as `space` holds beyond its size requests.
inline bool layoutSpaceExtrasMatch(const LayoutSpaceExtrasKey& key, const LayoutSpace& space) {
    if (key.kind != space.extrasKind)
        return false;
    switch (key.kind) {
        case LayoutSpaceExtras_Cell: return layoutCellSpacesEqual(key.cell, *space.extras.cell);
        case LayoutSpaceExtras_Stretch: return layoutMathStretchesEqual(key.stretch, *space.extras.stretch);
        case LayoutSpaceExtras_Subgrid: return key.subgrid == space.extras.subgrid->key;
        default: return true;
    }
}

// Returns the fragmentainer that a box laid out in `space` is laid out in, or null outside a fragmentation context.
inline const LayoutFragmentainer* PR_NULLABLE layoutSpaceFragmentainer(const LayoutSpace& space) {
    return space.fragmentation != nullptr ? space.fragmentation->fragmentainer : nullptr;
}

// Returns the token that a box laid out in `space` resumes from, or null for its first fragment or outside a
// fragmentation context.
inline const LayoutBreakToken* PR_NULLABLE layoutSpaceResume(const LayoutSpace& space) {
    return space.fragmentation != nullptr ? space.fragmentation->resume : nullptr;
}

// A space that outlives the call that received it, as the memos and handoffs of a layout keep the spaces that they
// answer: the space with what it names by pointer, which lasts only for that call, held by value, and its pointers
// cleared. Nothing lays out in a stored space; a layout compares it with a space that it is given (layoutStoredSpace).
struct LayoutStoredSpace {
    LayoutSpace space;              // with no fragmentation context and no extras
    LayoutSpaceExtrasKey extras;    // the extras of the space (LayoutSpace::extras)
};

// Returns `space` as a stored space.
inline LayoutStoredSpace layoutStoredSpace(const LayoutSpace& space) {
    LayoutStoredSpace stored{.space = space, .extras = layoutSpaceExtrasKey(space)};
    stored.space.fragmentation = nullptr;
    layoutSpaceSetCell(stored.space, nullptr);
    return stored;
}

// Returns true if a box laid out in `space` is out of flow, so that its containing block sizes the space.
inline bool layoutSpaceIsOutOfFlow(const LayoutSpace& space) {
    return space.autoInline != LayoutAutoSize_Style;
}

// Returns true if a percentage of `base` resolves. A block-axis base is negative if it is indefinite.
inline bool layoutIsDefinite(PrLayoutUnit base) {
    return base >= kLayoutUnitZero;
}

// ---------------------------------------------------------------------------------------------------------------------
// Results

// What laying out a block-level box gives its parent.
struct LayoutResult {
    const LayoutFragment* PR_NULLABLE fragment; // a reference the caller takes; null if it stopped

    // The margins that collapse through its block-start edge, including its own, and those that collapse through its
    // block-end edge. If the two are adjoining, the margins after it collapse with both.
    LayoutStrut start;
    LayoutStrut end;

    PrLayoutUnit marginInlineStart; // where its border box starts within its containing block's content box

    // In a context that it does not establish: its border box's block-start edge, if its layout found it, or
    // kLayoutOffsetNone. `cleared` says whether clearance put it there.
    PrLayoutUnit top = kLayoutOffsetNone;

    // Where the margins before it resolve, if it stopped there with floats waiting for them, or kLayoutOffsetNone. The
    // box that holds the floats lays out again with the margins resolved.
    PrLayoutUnit resolution = kLayoutOffsetNone;

    // What it read of its context, which its parent records when it places it: a block range from its border box's
    // block-start edge, empty if readLo >= readHi. A cached result that reads nothing at its position gives the range
    // it read when it was laid out, because only placing it says where that is.
    PrLayoutUnit readLo;
    PrLayoutUnit readHi;

    LayoutResultFlags flags;
    bool cleared;

    // The unplaced floats that it holds while collapsing through. Its parent lays it out again once it knows where to
    // place them.
    LayoutLineSides unplaced;

    // Where the box resumes in the next fragmentainer, a reference that the caller takes, or null if it finished in the
    // fragmentainer of its space (layout_fragmentation.h).
    const LayoutBreakToken* PR_NULLABLE token;
};

// Returns true if a layout stopped where the margins before the box resolve, and created no fragment.
inline bool layoutResultStopped(const LayoutResult& result) {
    return result.resolution != kLayoutOffsetNone;
}

// What laying out a box that is placed apart from the flow -- an atomic inline, or a float -- gives its parent.
struct LayoutAtomic {
    const LayoutFragment* PR_NULLABLE fragment; // a reference the caller takes
    PrLayoutUnit margin[LayoutSide_Count];      // by LayoutSide; auto margins are zero

    // The baseline it aligns by, from its border box's line-over edge (css-inline-3/#baseline-source). This is the
    // baseline that its baseline-source picks, with its baseline set. If it has none, it is its margin box's line-under
    // edge, with a set synthesized from its margin box (CSS2/#leading). An atomic inline's margins, baseline and
    // relative offset are in the frame that its line places it in (layoutLineFrame), and a float's are in its
    // containing block's writing mode.
    LayoutBaseline baseline;
    LayoutLogicalOffset relative;   // where relative positioning moves it from its place
};

// What measuring a box gives (layoutMeasure): the block size of its border box in its own block axis, and its baselines
// as it exports them, if the measurement asked for them.
struct LayoutMeasurement {
    PrLayoutUnit blockSize;
    LayoutBaseline first;
    LayoutBaseline last;
};

// Returns the margin box of an atomic layout, in `mode`.
inline LayoutLogicalSize layoutAtomicMarginBox(const LayoutAtomic& atomic, LayoutMode mode) {
    LayoutLogicalSize size = layoutLogicalSize(mode, atomic.fragment->extent);
    const PrLayoutUnit* margin = atomic.margin;
    return LayoutLogicalSize{
        margin[LayoutSide_InlineStart] + size.inlineSize + margin[LayoutSide_InlineEnd],
        margin[LayoutSide_BlockStart] + size.blockSize + margin[LayoutSide_BlockEnd],
    };
}

// ---------------------------------------------------------------------------------------------------------------------
// Intrinsic sizes

// What intrinsic sizing measures a box in (css-sizing-3/#intrinsic-sizes): its containing block, as a space states it,
// but with no inline base, because inline percentages are cyclic while the box's contribution decides the size of its
// containing block.
struct LayoutIntrinsicInput {
    LayoutMode mode;                // the containing block's writing mode, whose inline axis is the box's
    PrLayoutUnit percentBlock;      // what the box's block-axis percentages resolve against; negative if indefinite
    PrLayoutUnit blockLimit;        // same as LayoutSpace::blockLimit
    PrLayoutVec fallback;           // same as LayoutSpace::fallback

    // What a parent grid gives the box as a subgrid, or null (LayoutSpace::extras). Only the box reads it.
    const LayoutSubgridSpace* PR_NULLABLE subgrid;
};

// Returns the input that measures a box laid out in `space`: its containing block, but with no inline base.
inline LayoutIntrinsicInput layoutIntrinsicInputFromSpace(const LayoutSpace& space) {
    return LayoutIntrinsicInput{
        .mode = space.mode,
        .percentBlock = space.percentBlock,
        .blockLimit = space.blockLimit,
        .fallback = space.fallback,
        .subgrid = layoutSpaceSubgrid(space),
    };
}

// A box's min-content and max-content inline sizes or contributions, and which parts of the input they read, so that a
// measurement with another input may differ.
struct LayoutIntrinsicSizes {
    PrLayoutUnit minContent;
    PrLayoutUnit maxContent;
    bool readsPercentBlock;
    bool readsFallback;

    // True if the box's own fit-content size fills the available space, whatever its max-content size. A table sets it
    // if its percentage columns ask for more than the whole table. The max-content size stays what the content needs,
    // and is what the box contributes to its container.
    bool fillsAvailable;

    // True if the sizes are the size that the box's preferred aspect ratio transfers from its definite block size,
    // which its automatic minimum already floors (css-sizing-4/#aspect-ratio-automatic).
    bool transferred;
};

// ---------------------------------------------------------------------------------------------------------------------
// State

// A containing block of boxes out of flow: its rectangle from its holder's top left, its writing mode, and the fallback
// that the content of its holder is given (LayoutSpace::fallback).
struct LayoutAbsoluteBlock {
    PrLayoutRect rect;
    LayoutMode mode;
    PrLayoutVec fallback;
};

// The containing block that a positioned inline box forms, found once while its holder lays out the boxes it holds.
struct LayoutInlineBlock {
    LayoutNodeIndex node;
    LayoutAbsoluteBlock block;
};

// A layout of a box that a measurement made during the running layout. The box's final layout takes it if its space is
// the same and the tree's layout inputs are as they were (layoutFinal): a styler's change since may have styled the
// content of a container in the box for another state (LayoutTree::edits). It holds a reference to the result's
// fragment.
struct LayoutHandoff {
    LayoutNodeIndex node;
    LayoutStoredSpace space;
    LayoutRequests requests;
    LayoutResult result;
    uint64_t edits;                 // LayoutTree::edits when it was made
};

// A measurement made by a layout that keeps no records (LayoutState::reuse). The layout gives it again for the same
// request while it runs and while the tree's layout inputs are as they were (LayoutTree::edits): a styler's change
// since may have styled the box's content for another state of a container around it, which the request does not
// decide.
struct LayoutMemo {
    LayoutNodeIndex node;
    LayoutStoredSpace space;
    LayoutRequests requests;
    LayoutMeasureKind kind;
    LayoutMeasurement answer;
    uint64_t edits;                 // LayoutTree::edits when it was made
};

// Intrinsic sizes found by a layout that keeps no records. The layout gives them again for the same input while it
// runs, in the same way as measurements (LayoutMemo).
struct LayoutIntrinsicMemo {
    LayoutNodeIndex node;
    LayoutIntrinsicInput input;
    LayoutIntrinsicSizes sizes;
    uint64_t edits;                 // LayoutTree::edits when it was made
};

// The scratch memory a tree keeps between layouts.
struct LayoutScratch {
    RawArray<LayoutLogicalChild> children; // the children of fragments being made, innermost last

    // The boxes out of flow that the holders being made gathered, the fragments of those they hold, and the containing
    // blocks of inline boxes that they found, each innermost last.
    RawArray<LayoutPending> pending;
    RawArray<LayoutChild> held;
    RawArray<LayoutInlineBlock> inlineBlocks;

    PrTextGlyphBuffer* glyphs;
    LayoutShapingScratch* shaping;
    LayoutInlineScratch* PR_NULLABLE inlines;     // made the first time a layout reaches an inline formatting context
    RawArray<LayoutInlineShaping*> shapings;      // the inline formatting contexts layoutShapeAhead shapes
    RawArray<LayoutHandoff> handoffs;             // the running layout's handoffs, released at its end
                                                  // (layoutEndLayout)
    HashIndex handoffIndex;                       // the handoffs not yet taken, by KeyIndex::hashOf their node
    RawArray<LayoutMemo> memos;                   // the running layout's memos, which its end empties (layoutEndLayout)
    HashIndex memoIndex;                          // the memos by KeyIndex::hashOf their node
    RawArray<LayoutIntrinsicMemo> intrinsicMemos; // the running layout's intrinsic memos, which its end empties
    HashIndex intrinsicMemoIndex;                 // the intrinsic memos by KeyIndex::hashOf their node
    RawArray<LayoutBandsMemo*> bands;             // the running layout's flex and grid content in fragmentation
                                                  // contexts, which its end frees (layoutEndLayout)
    HashIndex bandIndex;                          // the band memos by KeyIndex::hashOf their node
    LayoutFlexScratch* PR_NULLABLE flex;          // made the first time a layout reaches a flex container
    LayoutTableScratch* PR_NULLABLE table;        // created the first time that a layout reaches a table
    LayoutGridScratch* PR_NULLABLE grid;          // made the first time a layout reaches a grid container

    // The boxes that the running layout laid out with break tokens, whose results no cache entry keeps, and whose marks
    // its end clears (layoutEndLayout), since it laid them out from their current inputs.
    RawArray<LayoutNodeIndex> broken;

    // What the math boxes being made draw beside their children, innermost last (layoutMathFinish).
    RawArray<LayoutMathPaint> mathPaints;
    RawArray<PrFontGlyph> mathGlyphs;
};

// Creates empty scratch memory, and frees it.
LayoutScratch* layoutScratchCreate(void);
void layoutScratchDestroy(LayoutScratch* PR_NULLABLE scratch);

// What every step of a layout reads.
struct LayoutState {
    LayoutTree* tree;
    LayoutStyles* styles;
    LayoutScratch* scratch;
    PrLayoutTreeStats* stats;
    PrLayoutVec viewport;           // the extent of the layout, the initial containing block's

    // The least that a fragmentainer would have to grow by for the content that a break pushed past its end to fit, the
    // least over the breaks since a balancing column set last reset it, or INT32_MAX if none pushed anything.
    PrLayoutUnit fragmentShortage = PrLayoutUnit{INT32_MAX};

    // The block size of the tallest fragmentainer that content which avoids breaking inside, and broke at the top of
    // one because it did not fit, would need to fit whole, over the breaks since a balancing column set last reset it.
    // Balancing treats such content as it does monolithic content (css-break-3/#unforced-breaks).
    PrLayoutUnit fragmentUnbreakable = kLayoutUnitZero;

    // Whether anything laid out or measured since the innermost box that clears this flag read the fallback of the
    // space or input it was given (LayoutSpace::fallback). A box clears the flag before its content, and sets it again
    // afterward if it was set before, so that each box learns of its own subtree's reads.
    bool readsFallback;

    // Whether anything laid out since the innermost box in a context that clears this flag laid its lines out
    // differently for the clamp of its line-clamp container (LayoutClamp): its lines that planning saw ended at the
    // clamp point, one of them ended with the block overflow ellipsis, or it broke balanced lines as stable. Such a
    // result holds only for that clamp, and is not kept. A line-clamp container keeps the flag from escaping it.
    bool readsClamp;

    // Results are taken from the boxes' caches if they hold, and written to them. A layout from scratch neither reads
    // nor writes the caches, and does not read what has changed.
    bool reuse;
};

// Records in `state` that content which avoids breaking inside breaks at the top of `fragmentainer`, past whose end it
// reaches by `over` (LayoutState::fragmentUnbreakable).
inline void layoutUnbreakableBreaks(LayoutState& state, const LayoutFragmentainer& fragmentainer, PrLayoutUnit over) {
    state.fragmentUnbreakable = layoutUnitMax(state.fragmentUnbreakable, fragmentainer.blockSize + over);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
