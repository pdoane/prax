// Exclusions: the floats of a block formatting context, the space they leave, and the record of what a layout read of
// them.
//
// CSS2 - https://drafts.csswg.org/css2/
//
// A block formatting context keeps the margin boxes of its floats in its own coordinates. The line axis runs from the
// line-left edge of its content box, and the block axis from the block-start edge of its content box. Every box within
// a context has the writing mode of the context, apart from its direction, so these axes are the same for all of them.
//
// Every query of the space the floats leave is recorded in the reads of the layout that made it, so that the result of
// a layout can be reused if it would read the same values again (layout_cache.h).

#pragma once

#include "pr/layout_style.h"
#include "pr/raw_array.h"

#include "layout/src/layout_index.h"
#include "layout/src/layout_unit.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// ---------------------------------------------------------------------------------------------------------------------
// Floats

// The sides of the line a float can take, as bits.
enum {
    LayoutLineSide_Left = 1 << 0,
    LayoutLineSide_Right = 1 << 1,
    LayoutLineSide_Both = LayoutLineSide_Left | LayoutLineSide_Right,
};
typedef uint8_t LayoutLineSides;

// No offset: an aggregate of no floats, a read of nothing, or a block offset not yet known.
constexpr PrLayoutUnit kLayoutOffsetNone = PrLayoutUnit{kLayoutUnitMin};

// The margin box of a float, in the coordinates of its context, and its side. An exclusion with no block size excludes
// nothing.
struct LayoutExclusion {
    PrLayoutUnit left;
    PrLayoutUnit right;
    PrLayoutUnit top;
    PrLayoutUnit bottom;
    LayoutLineSides side;
};

// Returns true if two exclusions are the same.
inline bool operator==(const LayoutExclusion& a, const LayoutExclusion& b) {
    return a.left == b.left && a.right == b.right && a.top == b.top && a.bottom == b.bottom && a.side == b.side;
}

// The number of floats a context holds, and the values that only grow as floats are added: the block-start of the last
// float (CSS2/#float-position rule 5), and the greatest block-end on each side and over all floats. A context can be
// cut back to a mark.
struct LayoutExclusionMark {
    uint32_t count;
    PrLayoutUnit lastTop;
    PrLayoutUnit lowest[2];         // by side: left, right
    PrLayoutUnit lowestAll;
};

struct LayoutBreakToken;

// A float that breaks in a fragmentainer, which the root of its context resumes at the top of the next one: the
// exclusion that it placed, by index, and its token, a reference that the context holds (css-break-4/#parallel-flows).
struct LayoutBrokenFloat {
    uint32_t exclusion;
    const LayoutBreakToken* token;
};

// The clamp that the lines of a line-clamp container's context read in the layout of its content up to its clamp point
// (layout_clamp.h).
struct LayoutClamp {
    // The block offset in the context of the line that ends with the block overflow ellipsis, after which the content
    // ends, or kLayoutOffsetNone for none, and the block container whose inline formatting context holds it: a line of
    // another container at the same offset does not end with the ellipsis. A result in the context that spans it holds
    // only for this clamp.
    PrLayoutUnit ellipsisAt;
    LayoutNodeIndex ellipsisContainer;

    // Set by the layout if a line of `ellipsisContainer` at `ellipsisAt` ended with the ellipsis.
    bool ellipsized;

    // True for a layout that breaks the lines that text-wrap-style: balance would break as stable breaks them, to find
    // the clamp point (css-overflow-4/#continue), with no `ellipsisAt`. A result with lines broken so reads the clamp.
    bool stable;

    // The boxes in flow in the context that hold the clamp point, the outermost first. Content in one of them breaks
    // where it crosses the end of the clamp's fragmentainer, though the box itself ends before it, as content that
    // overflows a box elsewhere does not: that content comes before the clamp point.
    const LayoutNodeIndex* PR_NULLABLE holders;
    uint32_t holderCount;
};

// The floats of one block formatting context, in placement order, and those of them that break. Also the clamp of the
// context if its root is a line-clamp container that a layout clamps, which every line of the context reads
// (layout_clamp.h).
struct LayoutExclusions {
    RawArray<LayoutExclusion> floats;
    LayoutExclusionMark mark;
    RawArray<LayoutBrokenFloat> broken;
    LayoutClamp* PR_NULLABLE clamp;
};

// Initializes exclusions to empty, and frees them, leaving them empty.
void layoutExclusionsInit(LayoutExclusions& exclusions);
void layoutExclusionsReset(LayoutExclusions& exclusions);

// Adds a float and updates the values that grow with it.
void layoutExclusionsAdd(LayoutExclusions& exclusions, const LayoutExclusion& exclusion);

// Cuts the floats back to `mark`.
void layoutExclusionsCut(LayoutExclusions& exclusions, const LayoutExclusionMark& mark);

// ---------------------------------------------------------------------------------------------------------------------
// Reads

// A floor that a layout read, from the floats that existed when the layout began. Holds the value of the floor and the
// least offset it was compared with. A floor below that offset bounds nothing.
struct LayoutFloorRead {
    bool read;
    PrLayoutUnit value;
    PrLayoutUnit limit;
};

// What a layout of a box and its subtree read of the floats of its context, in the coordinates of the context, while
// the layout runs. These are the floats that existed when the layout began, not those it placed, which are its output.
struct LayoutReads {
    LayoutExclusionMark entry;      // the floats it reads
    PrLayoutUnit lo;                // the block range covered by its space queries; empty if lo >= hi
    PrLayoutUnit hi;
    LayoutFloorRead clearance[2];   // the lowest block-ends by side
    LayoutFloorRead lastTop;
};

// Starts the reads of a layout that begins now.
LayoutReads layoutReadsBegin(const LayoutExclusions& exclusions);

// Notes that a layout read the floats over [start, end), or a floor compared with `limit`.
inline void layoutReadsRange(LayoutReads& reads, PrLayoutUnit start, PrLayoutUnit end) {
    if (start.raw >= end.raw)
        return;
    if (reads.lo.raw >= reads.hi.raw) {
        reads.lo = start;
        reads.hi = end;
        return;
    }
    reads.lo = layoutUnitMin(reads.lo, start);
    reads.hi = layoutUnitMax(reads.hi, end);
}
inline void layoutReadsFloor(LayoutFloorRead& floor, PrLayoutUnit limit) {
    floor.limit = floor.read ? layoutUnitMin(floor.limit, limit) : limit;
    floor.read = true;
}

// Adds what `inner` read to `outer`. `inner` records a layout nested inside the layout that `outer` records. Adds the
// range of `inner` and its floors, since its floors read floats that `outer` reads too.
void layoutReadsMerge(LayoutReads& outer, const LayoutReads& inner);

// ---------------------------------------------------------------------------------------------------------------------
// Containing blocks

// The place of a containing block among the floats of its block formatting context: the floats of the context, the
// reads of the layout that queries them, and the content box of the containing block on the line axis.
struct LayoutContainingBlock {
    LayoutExclusions* exclusions;
    LayoutReads* reads;
    PrLayoutUnit lineLeft;
    PrLayoutUnit lineRight;
};

// Returns the inline-start offset, in the containing block of `direction`, of a box `size` long whose line-left edge is
// at `left`. layoutLineLeftFromInlineStart does the reverse.
inline PrLayoutUnit layoutInlineStartFromLeft(const LayoutContainingBlock& cb, PrTextDirection direction,
        PrLayoutUnit left, PrLayoutUnit size) {
    return direction == PrTextDirection_Ltr ? left - cb.lineLeft : cb.lineRight - (left + size);
}
inline PrLayoutUnit layoutLineLeftFromInlineStart(const LayoutContainingBlock& cb, PrTextDirection direction,
        PrLayoutUnit inlineStart, PrLayoutUnit size) {
    return direction == PrTextDirection_Ltr ? cb.lineLeft + inlineStart : cb.lineRight - inlineStart - size;
}

// ---------------------------------------------------------------------------------------------------------------------
// Queries

// The space between floats on a line, and whether no float met the range it was asked for.
struct LayoutSpan {
    PrLayoutUnit left;
    PrLayoutUnit right;
    bool free;
};

// A block offset and the space there.
struct LayoutFit {
    PrLayoutUnit y;
    LayoutSpan span;
};

// Returns the space within the containing block between the floats that meet [y, y + h): past the line-right edge of
// every left float and before the line-left edge of every right float. A range of no size meets the floats that hold y.
// The Among form considers only the first `count` floats, those placed before a mark.
LayoutSpan layoutExclusionsAvailableAmong(const LayoutContainingBlock& cb, PrLayoutUnit y, PrLayoutUnit h, uint32_t count);
inline LayoutSpan layoutExclusionsAvailable(const LayoutContainingBlock& cb, PrLayoutUnit y, PrLayoutUnit h) {
    return layoutExclusionsAvailableAmong(cb, y, h, cb.exclusions->floats.count);
}

// Returns the least block-end of a float past y, which is where the space can widen, or kLayoutOffsetNone if there is
// none.
PrLayoutUnit layoutExclusionsNextEdge(const LayoutContainingBlock& cb, PrLayoutUnit y);

// Returns the least offset at or below `y` at which the space over [offset, offset + h) is at least `inlineSize` wide,
// or no float meets that range, together with the space at that offset. Each step moves down to a distinct float
// block-end, so the search takes at most one step for each float.
LayoutFit layoutExclusionsFirstFit(const LayoutContainingBlock& cb, PrLayoutUnit y, PrLayoutUnit h,
    PrLayoutUnit inlineSize);

// Returns the greatest block-end of the floats on `sides`, or kLayoutOffsetNone if there is none. Records the read as a
// floor compared with `limit`.
PrLayoutUnit layoutExclusionsClearance(const LayoutContainingBlock& cb, LayoutLineSides sides, PrLayoutUnit limit);

// Places a float whose margin box is `inlineSize` by `blockSize` on `side`, at or below `top` and below the floats on
// `clears` (CSS2/#float-position). Adds the float and returns its margin box.
LayoutExclusion layoutExclusionsPlace(const LayoutContainingBlock& cb, PrLayoutUnit inlineSize,
    PrLayoutUnit blockSize, LayoutLineSides side, LayoutLineSides clears, PrLayoutUnit top);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
