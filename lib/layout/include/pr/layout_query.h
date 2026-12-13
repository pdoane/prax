// Geometry queries: the boxes of a tree's last layout, hit testing, and scroll state.
//
// Every query reads the tree as of its last prLayoutTreeLayout. The cost of a query for a node's boxes is proportional
// to the depth of the node, plus the number of parts of an inline box or line rectangles of a text.

#pragma once

#include "pr/base.h"
#include "pr/draw.h"
#include "pr/geom.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/string_view.h"
#include "pr/text.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Boxes

// The coordinates a geometry query answers in.
enum {
    // Viewport coordinates as painted: after the transforms of ancestor boxes and the scroll offsets of enclosing
    // scroll containers and the viewport.
    PrLayoutCoordinates_Viewport,

    // Initial containing block coordinates as laid out, before any transform or scroll.
    PrLayoutCoordinates_Layout,

    // Layout coordinates with each sticky box moved by its sticky offset at the tree's scroll offsets
    // (css-position-3/#stickypos-scroll), as offsetTop and offsetLeft measure
    // (cssom-view-1/#extensions-to-the-htmlelement-interface).
    PrLayoutCoordinates_Positioned,
};
typedef uint8_t PrLayoutCoordinates;

// Returns the border boxes of an element's boxes, or the line rectangles of a text node, from the last layout, in
// `coordinates`, in content order (cssom-view-1/#dom-element-getclientrects). An inline box's boxes are its parts on
// lines and its rows around the block-level boxes inside it, each row across its container's content box and as tall as
// the block's border box. A box that a fragmentation break crosses has a box for each of its fragments, in the
// fragmentainers in order (css-break-4/#fragmentation-model). A box under a rotation or skew yields its bounding
// rectangle, rounded outward to layout units. A box under a projection yields the bounding rectangle of the part of it
// that is drawn: the part nearer the eye than drawing's cut (kPrPathPolylineNearPlane) is cut away, and a box wholly
// behind the eye yields an empty rectangle at the origin. An element that generates no box, or an erased node, has
// none. Writes up to `capacity` rectangles to `out` and returns the total count.
uint32_t prLayoutNodeBoxes(PrLayoutTree* tree, PrLayoutNode node, PrLayoutCoordinates coordinates,
    PrLayoutRect* PR_NULLABLE out, uint32_t capacity);

// Returns the union of the node's boxes in `coordinates`, or an empty rectangle at the origin if it has none.
PrLayoutRect prLayoutNodeBounds(PrLayoutTree* tree, PrLayoutNode node, PrLayoutCoordinates coordinates);

// Returns the content box of a replaced element, which its content fills, from the top left of its border box, as the
// last layout gave it. Returns an empty rectangle at the origin for a node that is not a replaced element or has no
// box.
PrLayoutRect prLayoutNodeReplacedContent(PrLayoutTree* tree, PrLayoutNode node);

// Writes to `out` the clip that the box of `node` applies to its content as of the last layout, in viewport
// coordinates. In each axis in which its overflow clips, the clip is the overflow clip edge
// (css-overflow-4/#overflow-clip-margin), and in another axis it is unbounded. A clip rectangle cuts it
// (css-masking-1/#clip-property). Under a transform, the clip is the bounds of the transformed clip. Returns false if
// the node has no box or its box clips nothing.
bool prLayoutNodeContentClip(const PrLayoutTree* tree, PrLayoutNode node, PrLayoutRect* out);

// Returns the part of the node's bounds in viewport coordinates that the last layout shows: cut by the clip of every
// box that clips the node's boxes along their placements (prLayoutNodeContentClip), and by the viewport. A box under a
// transform is cut by the bounds of the clip as it maps, so the part may be larger than what is drawn, never smaller.
// Returns an empty rectangle at the origin if nothing of the node shows. A widget that animates asks for frames only
// while it shows.
PrLayoutRect prLayoutNodeShownBounds(PrLayoutTree* tree, PrLayoutNode node);

// Maps `point`, in viewport coordinates as painted, into the coordinates of the node's first box (prLayoutNodeBoxes),
// with the box's top left at the origin, through the inverse of every transform and scroll offset between them. The
// result is where the point lands in the box's own plane, which a box under a projection needs for positions within it,
// such as a slider's value under the pointer. Returns false if the node has no box, or if the point does not reach the
// box's plane: beyond a projection's horizon, or under a transform that collapses.
bool prLayoutNodeLocalPoint(PrLayoutTree* tree, PrLayoutNode node, PrLayoutVec point, PrLayoutVec* out);

// Maps `count` points in place from the coordinates of the node's first box (prLayoutNodeBoxes), with the box's top
// left at the origin, to viewport coordinates as painted, through every transform and scroll offset between them, as
// the box is drawn. This is the inverse of prLayoutNodeLocalPoint. Points are in CSS pixels. Returns false if the node
// has no box, or if a projection puts a point behind the eye.
bool prLayoutNodeMapFromBox(PrLayoutTree* tree, PrLayoutNode node, PrDVec2* PR_NULLABLE points, uint32_t count);

// Returns the physical extent of the content box of an element's box from the last layout: its border box less the
// borders and the padding, whose percentages resolved against its containing block. It holds the room that a scroll
// container's scrollbars take, as the sizes that its style gives do. Returns zero for an inline box, text, an element
// that generates no box, or an erased node, because no single box holds their content.
PrLayoutVec prLayoutNodeContentExtent(const PrLayoutTree* tree, PrLayoutNode node);

// Returns the block size of the content box of an element's box from the last layout, in the box's writing mode, summed
// across its fragments (css-break-4/#fragmentation-model): each fragment's border box less the borders and the padding
// that it keeps, which a break slices away at its sides unless the box clones them (box-decoration-break). Returns a
// negative size for an inline box, text, an element that generates no box, or an erased node.
PrLayoutUnit prLayoutNodeContentBlockSize(PrLayoutTree* tree, PrLayoutNode node);

// Returns the inline size of the containing block of an element's box from the last layout, which the percentages of
// its margins and padding resolved against (css-box-4/#margin-physical, css-box-4/#padding-physical). Returns a
// negative size for an inline box, text, an element that generates no box, or an erased node.
PrLayoutUnit prLayoutNodeContainingInlineSize(const PrLayoutTree* tree, PrLayoutNode node);

// Writes up to `capacity` of the used sizes of the tracks of the grid container `node` along `axis` to `out`, from the
// start of its implicit grid, as its last layout sized them, and returns the number of its tracks. A collapsed track's
// size is zero (css-grid-1/#collapsed-grid-track). Returns zero if `node` is not a grid container with a box.
uint32_t prLayoutNodeGridTrackSizes(const PrLayoutTree* tree, PrLayoutNode node, PrLayoutGridAxis axis,
    PrLayoutUnit* PR_NULLABLE out, uint32_t capacity);

// Writes up to `capacity` of the names that the template of the grid container `node` gives the lines along `axis` to
// `out`, and returns the number of names. Each name's line is counted from the start of the implicit grid of the
// container's last layout, whose automatic repetition is repeated as that layout repeated it. Along an axis that the
// layout subgridded, they are the names of the container's own <line-name-list>, whose auto-fill repetition repeats as
// many times as fit the lines of its span (css-grid-2/#resolved-track-list-subgrid). The names are in order of their
// lines, and those of one line in the order that the template gives them. Names that areas give their edges, and names
// that a parent grid gives a subgrid's lines, are not among them. Returns zero if `node` is not a grid container with a
// box.
uint32_t prLayoutNodeGridLineNames(const PrLayoutTree* tree, PrLayoutNode node, PrLayoutGridAxis axis,
    PrLayoutGridLineName* PR_NULLABLE out, uint32_t capacity);

// Returns true if the last layout of the grid container `node` took its tracks along `axis` from its parent grid, as a
// subgrid (css-grid-2/#subgrids). Returns false if `node` is not a grid container with a box.
bool prLayoutNodeGridIsSubgridded(const PrLayoutTree* tree, PrLayoutNode node, PrLayoutGridAxis axis);

// Returns the text that the tree interned for `name` (prLayoutNameIntern), valid for the tree's life.
PrStringView prLayoutNameText(const PrLayoutTree* tree, PrLayoutName name);

// Returns the text that the tree interned for `string` (prLayoutStringIntern), valid for the tree's life, or the null
// view for kPrLayoutStringNone. The empty string is a view of no bytes that is not null.
PrStringView prLayoutStringText(const PrLayoutTree* tree, PrLayoutString string);

// Returns the used width of the border at `side` of a box styled as `node` is: its style's width snapped as a line
// width at the tree's target pixel ratio (css-values-4/#snap-as-a-line-width). Returns zero for text or an erased node.
PrLayoutUnit prLayoutNodeBorderWidth(const PrLayoutTree* tree, PrLayoutNode node, PrRectSide side);

// ---------------------------------------------------------------------------------------------------------------------
// Text positions
//
// A position in text (PrLayoutTextPosition) stands where the last layout gives it a place where some part of the text
// holds it: the edge of a cluster, the end of a line that a preserved segment break ends, or a point inside a cluster
// that stands for several characters. Such a cluster is a ligature, or a space that a run of white space collapsed to,
// and a position inside it stands at the fraction of its advance that the bytes before the position make of its bytes.
// A position in text that no line holds, such as white space that collapsed away at the start of a line, stands where
// the text nearest it in the order of the text starts or ends. In bidi text, a cluster's start in the order of the text
// is its right edge at an odd level, and two positions that a level boundary separates may stand far apart.

// Writes the caret before byte `offset` of the text node `text`, clamped to the text's size, from the last layout, in
// `coordinates`, to `out`. The caret has no extent along its line and spans the content area of the text across it, so
// it is a vertical segment on a horizontal line. Returns false if the last layout drew none of the node's text.
bool prLayoutNodeTextCaret(PrLayoutTree* tree, PrLayoutNode text, uint32_t offset, PrTextAffinity affinity,
    PrLayoutCoordinates coordinates, PrLayoutRect* out);

// Returns the rectangles that the bytes from `start` to `end` of the text node `text` cover in the last layout, in
// `coordinates`, in content order: one for each part of the text on a line in one direction that holds some of them,
// across the content area of the text (cssom-view-1/#dom-range-getclientrects). Writes up to `capacity` rectangles to
// `out` and returns the total count.
uint32_t prLayoutNodeTextRangeBoxes(PrLayoutTree* tree, PrLayoutNode text, uint32_t start, uint32_t end,
    PrLayoutCoordinates coordinates, PrLayoutRect* PR_NULLABLE out, uint32_t capacity);

// Returns true if, as of the last layout, a line of the block container `element` ends in a visible ellipsis because
// text-overflow cut off its content (css-overflow-4/#text-overflow). The layout records this as it places the line, so
// the query does not need to read any text.
bool prLayoutNodeEndsInEllipsis(PrLayoutTree* tree, PrLayoutNode element);

// What a query of text asks of the document, for what depends on the content that a node presents, which the tree does
// not know.
typedef struct PrLayoutNodeFilter {
    void* PR_NULLABLE context;

    // Returns true if `node` is no part of what the query reads. The rendered text steps ask it of every node, and an
    // element that it skips takes its content with it. The queries of positions and lines ask it of text nodes alone.
    // Null keeps every node.
    bool (*PR_NULLABLE skips)(void* PR_NULLABLE context, PrLayoutNode node);
} PrLayoutNodeFilter;

// Returns the text of the children of `root` as the last layout holds it, with white space processed and text
// transformed, and with line breaks and tabs between its boxes (html/#rendered-text-collection-steps). A collapsible
// space is removed at the start and the end of a segment and next to a forced line break, and is kept where a line
// wraps. The caller releases the string. The first query after a layout indexes every text node, and later queries are
// linear in the nodes of `root`.
PrRawString prLayoutNodeRenderedText(PrLayoutTree* tree, PrLayoutNode root, const PrLayoutNodeFilter* PR_NULLABLE filter);

// Returns the part of the rendered text of the children of `root` (prLayoutNodeRenderedText) from `start` to `end`,
// positions in text nodes of `root`, with `start` first in content order: the characters of the text nodes between
// them, those of `start`'s node from its offset and those of `end`'s node before its offset, and what separates the
// boxes between them. Returns the empty string if either position is not in a text node of `root`.
PrRawString prLayoutRangeRenderedText(PrLayoutTree* tree, PrLayoutNode root, PrLayoutTextPosition start,
    PrLayoutTextPosition end, const PrLayoutNodeFilter* PR_NULLABLE filter);

// Writes the position in the text of `root` or its descendants, in the last layout, nearest `point` in `coordinates`,
// viewport or layout, to `out` (cssom-view-1/#dom-document-caretpositionfrompoint). The position is in the text of the
// box under the point: the topmost box of `root` that a hit test finds there, or if that holds no text, the nearest box
// around it that does, up to `root`. A point beside a line, between paragraphs or past the end of a column so finds the
// text of that column, not that of a box beside it level with the point. In layout coordinates, the box is the one laid
// out under the point, wherever a transform moves it, and a scroll container is under all of its scrollable overflow,
// where its content lies at no scroll offset. In that text, the nearest line is the one nearest the point across lines,
// and the nearest position on it the nearest along it. The text nodes that `filter` skips are left out. Returns false
// if the last layout drew none of their text, or if the point does not reach the plane of any line that holds it. The
// search visits the boxes whose text could be nearer the point than the nearest it has found, so its cost follows the
// text around the point and the depth of the tree there, not the size of `root`.
bool prLayoutTextPositionFromPoint(PrLayoutTree* tree, PrLayoutNode root, PrLayoutVec point,
    PrLayoutCoordinates coordinates, const PrLayoutNodeFilter* PR_NULLABLE filter, PrLayoutTextPosition* out);

// Writes the offset nearest `point` in the text node `text`, in viewport coordinates as painted, and the affinity that
// puts a caret there on the line nearer the point: a position at a soft wrap stands on either line. Returns false as
// prLayoutTextPositionFromPoint does.
bool prLayoutTextOffsetNear(PrLayoutTree* tree, PrLayoutNode text, PrLayoutVec point, uint32_t* offset, PrTextAffinity* affinity);

// Which line a query of lines answers for, relative to the line that holds a position.
enum {
    PrLayoutLineStep_Same,
    PrLayoutLineStep_Next,          // the following line in content order
    PrLayoutLineStep_Previous,
};
typedef uint8_t PrLayoutLineStep;

// A place on a visual line where a caret can stand: a grapheme cluster's edge, or the end of the line. A run of white
// space that collapsed to one space has a place at each end only.
typedef struct PrLayoutLineStop {
    PrLayoutTextPosition position;
    PrTextAffinity affinity;

    // The layout coordinate in px along the line's axis, which grows in the line-right direction: x on a horizontal
    // line, y on a vertical line, and -y on a line that runs upward. A goal in these units survives transforms and
    // scrolling.
    float along;
} PrLayoutLineStop;

// What decides how a line's text runs: the writing mode of the block container that holds it, and the direction of its
// paragraph, which is the container's unless unicode-bidi: plaintext takes it from the paragraph's own text.
typedef struct PrLayoutLineInfo {
    PrTextDirection direction;
    PrLayoutWritingMode writingMode;

    // The stops of a query of lines that come first and last in the order of the text.
    uint32_t startStop;
    uint32_t endStop;

    // The line box of a query of lines, in layout coordinates.
    PrLayoutRect bounds;
} PrLayoutLineInfo;

// Writes the direction and the writing mode of the line that would hold `offset` of the text node `text` to `info`,
// leaving its stops zero. It reads only the styles and the text, so it holds for text that changed since the last
// layout.
void prLayoutNodeLineInfo(const PrLayoutTree* tree, PrLayoutNode text, uint32_t offset, PrLayoutLineInfo* info);

// Writes the stops of a line of the text of `root` or its descendants to `out`, up to `capacity`, in order of `along`,
// and returns the total count. The line is the one that holds `position` at `affinity`, or a line next to it, by
// `step`. Where two parts of the text meet, the line has a stop at the same `along` for each part. Lines are in content
// order. The text nodes that `filter` skips are left out, and a line that holds none of the rest, as one holding
// nothing but a br, has no stops, so it is not among them. Returns zero if there is no such line, or if the text of
// `position`'s node changed since the last layout. The cost is proportional to the text fragments of the lines it
// reads: the line, and for a line next to it, those that a walk in content order passes between the two.
uint32_t prLayoutLineStops(PrLayoutTree* tree, PrLayoutNode root, PrLayoutTextPosition position,
    PrTextAffinity affinity, PrLayoutLineStep step, const PrLayoutNodeFilter* PR_NULLABLE filter,
    PrLayoutLineInfo* PR_NULLABLE info, PrLayoutLineStop* PR_NULLABLE out, uint32_t capacity);

// Returns the text node after or before `text` in the content of `root` that the last layout placed and `filter` does
// not skip, or kPrLayoutNodeNone if there is none. `text` may be any node of `root`, and the search starts past it in
// preorder: the next node is the first of its descendants. Writes whether no block boundary, br or replaced element
// separates them to `contiguous`, so that a word or a cluster can span the two.
PrLayoutNode prLayoutNodeTextNext(const PrLayoutTree* tree, PrLayoutNode root, PrLayoutNode text,
    const PrLayoutNodeFilter* PR_NULLABLE filter, bool* contiguous);
PrLayoutNode prLayoutNodeTextPrevious(const PrLayoutTree* tree, PrLayoutNode root, PrLayoutNode text,
    const PrLayoutNodeFilter* PR_NULLABLE filter, bool* contiguous);

// Returns a negative number, zero or a positive number as `a` comes before, is, or comes after `b` in preorder, where a
// node comes before its descendants. Nodes under different roots are in the order of their roots' indices. The cost is
// the depth of the two, and the number of siblings between their ancestors that are children of the nearest ancestor
// they share, not the number of nodes between them.
int32_t prLayoutNodeOrder(const PrLayoutTree* tree, PrLayoutNode a, PrLayoutNode b);

// Finds the nearest scroll container around `from` that must move to bring `rect`, in viewport coordinates as painted,
// into view, by as little as it can. Writes the offset to scroll it to, and moves `rect` with it, and returns it, or
// returns kPrLayoutNodeNone if no container must move. A caller scrolls the container and repeats from it. Uses the
// geometry of the last layout.
PrLayoutNode prLayoutNodeRevealStep(PrLayoutTree* tree, PrLayoutNode from, PrLayoutRect* rect, PrLayoutVec* offset);

// ---------------------------------------------------------------------------------------------------------------------
// Containing blocks

// Returns true if the box of `node` is the containing block of the absolutely positioned boxes in it
// (prLayoutNodeHoldsAbsolute), or of the fixed boxes in it (prLayoutNodeHoldsFixed), as its record says
// (css-position-3/#def-cb). A box holds absolutely positioned boxes if it is positioned or a transform applies to it,
// and holds fixed boxes if a transform applies to it. A transform applies to any box except an inline box
// (css-transforms-1/#transformable-element). Text and line breaks hold none.
bool prLayoutNodeHoldsAbsolute(const PrLayoutTree* tree, PrLayoutNode node);
bool prLayoutNodeHoldsFixed(const PrLayoutTree* tree, PrLayoutNode node);

// ---------------------------------------------------------------------------------------------------------------------
// Hit testing

// Hit tests `point` in viewport coordinates, as painted. Returns the nodes whose boxes contain the point, topmost
// first: a text node by its line rectangles, an element by its border box. Boxes clipped at the point are excluded. A
// box under a transform contains the point if the transform's inverse maps the point into it, so a box under a
// projection is hit where it is drawn, and a point that maps behind the eye hits nothing in that box's plane. A box
// that hides its back and shows it is not hit, and neither is a box that is not visible or whose pointer events are
// none. Each node appears once, at its topmost box. Writes up to `capacity` nodes to `out` and returns the total count.
uint32_t prLayoutTreeHitTest(PrLayoutTree* tree, PrLayoutVec point, PrLayoutNode* PR_NULLABLE out, uint32_t capacity);

// Hit tests `point` as prLayoutTreeHitTest does, in a root other than the viewport's (PrLayoutRoot), such as the
// content of an SVG foreignObject that a replaced element's painter draws (prLayoutNodeDraw). `point` is in the root's
// coordinates, from the top left of its containing block. Returns zero if the last layout did not lay out `root`.
uint32_t prLayoutNodeHitTest(PrLayoutTree* tree, PrLayoutNode root, PrLayoutVec point,
    PrLayoutNode* PR_NULLABLE out, uint32_t capacity);

// ---------------------------------------------------------------------------------------------------------------------
// Scroll state

// Axes of a scroll container: those along which a user can scroll it, or along which a scroll that it cannot take
// chains to the containers around it.
enum {
    PrLayoutScrollFlag_X = 1 << 0,
    PrLayoutScrollFlag_Y = 1 << 1,
};
typedef uint8_t PrLayoutScrollFlags;

// The scroll state of a block box or the viewport, as of the last layout (css-overflow-3/#scroll-container). An offset
// is the scrollport's displacement from its unscrolled position, the scroll origin, which is the corner of the padding
// box that is block-start and inline-start in the box's writing mode. The offset is negative toward an origin at the
// right or bottom edge (cssom-view-1/#scroll-an-element). A box that is not a scroll container has an empty range.
//
// The scrollport is the padding box, or the viewport, less the room that the scrollbars take beside it
// (prLayoutTreeSetScrollbarKind). It lies at `portOffset` in `extent`, the border box or the viewport's extent.
typedef struct PrLayoutScrollInfo {
    PrLayoutVec offset;             // the scroll offset, within the range
    PrLayoutRect range;             // smallest scroll offsets as left and top, greatest as right and bottom
    PrLayoutVec extent;             // the border box, or the viewport's extent
    PrLayoutVec portOffset;         // the scrollport's top left, from the top left of `extent`
    PrLayoutVec portExtent;         // the scrollport
    PrLayoutRect content;           // the scrolling area, from the unscrolled scrollport's top left, holding it
    PrLayoutScrollFlags scrollbars; // the axes along which a scroll container shows a scrollbar
    PrLayoutScrollFlags userAxes;   // the axes a user can scroll

    // The axes along which a user's scroll that the container cannot take passes on to the containers around it
    // (css-overscroll-1/#scroll-chaining). A scroll passes along an axis that is not scrollable, and overscroll
    // behavior decides the scrollable axes, those that the user cannot scroll too.
    PrLayoutScrollFlags chainAxes;

    bool scrollContainer;           // true for a scroll container; always true for the viewport, never for the root
} PrLayoutScrollInfo;

// Writes the scroll state of the element, or of the viewport for kPrLayoutNodeNone, to `out`. Returns false and writes
// nothing if the element generates no block box.
bool prLayoutNodeScrollInfo(PrLayoutTree* tree, PrLayoutNode element, PrLayoutScrollInfo* out);

// Writes to `out`, by PrRectSide, the scroll padding of the scroll container `element`, or of the viewport for
// kPrLayoutNodeNone, which takes the root's (PrLayoutScrollStyle): how far its scrollport is inset to the area where a
// scroll places what it brings into view, resolved against the scrollport's extent as of the last layout. Returns false
// and writes nothing if the element is not a scroll container.
bool prLayoutNodeScrollPadding(PrLayoutTree* tree, PrLayoutNode element, PrLayoutUnit* out);

// Returns true if the box of `node` stays where it is in the viewport as the viewport scrolls: a box out of flow on the
// way from it to the viewport along its containing blocks is fixed, and the viewport is that box's containing block
// (css-position-3/#fixed-cb).
bool prLayoutNodeFixedToViewport(const PrLayoutTree* tree, PrLayoutNode node);

// Writes to `out`, by PrRectSide, the scroll margin of the box of `element` (PrLayoutScrollStyle): how far a scroll
// that brings the box into view outsets its border box.
void prLayoutNodeScrollMargin(const PrLayoutTree* tree, PrLayoutNode element, PrLayoutUnit* out);

// Returns the scroll container that scrolls the box of `node`, as of the last layout: the nearest scroll container that
// contains it, following a box out of flow to its containing block (css-position-3/#def-cb). Returns kPrLayoutNodeNone
// for the viewport.
PrLayoutNode prLayoutNodeScrollContainer(const PrLayoutTree* tree, PrLayoutNode node);

// Returns the nearest box around the box of `node` that clips its content, as of the last layout: one whose overflow
// clips in an axis, or that has a clip rectangle. The search follows a box out of flow to its containing block
// (css-position-3/#def-cb). Returns kPrLayoutNodeNone if only the viewport clips it.
PrLayoutNode prLayoutNodeClipContainer(const PrLayoutTree* tree, PrLayoutNode node);

// Returns the nearest box, from the box of `node` outward, that is positioned or makes a stacking context, and so
// paints as a unit in its stacking context (CSS2/#elaborate-stacking-contexts). Returns kPrLayoutNodeNone if there is
// none below the root.
PrLayoutNode prLayoutNodeStackingAncestor(const PrLayoutTree* tree, PrLayoutNode node);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
