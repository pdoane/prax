// Stacking: the boxes each stacking context paints whole, sorted by stack level and tree order.
//
// CSS2 - https://drafts.csswg.org/css2/
// css-position-4 - https://drafts.csswg.org/css-position-4/
//
// A stacking context paints the boxes in it that are below level 0 after its own decoration, and those at level 0 and
// above after its content, each level in tree order (CSS2/#elaborate-stacking-contexts,
// css-position-4/#paint-a-stacking-context). Inside a flex or grid container, the children and the boxes in them are in
// order-modified document order (css-flexbox-2/#painting, css-grid-1/#z-order). Which boxes those are, at which levels
// and in which contexts, depends only on the box tree and the styles. A context's list is found from the box tree when
// a paint first needs it. The tree keeps the list current as the tree changes: inserting, removing or restyling a box
// moves the entries of its subtree, each to its place by level and then by order-modified document order. Layout
// changes no list. Each box of a list is where the last layout placed it (LayoutPlacement).

#pragma once

#include "pr/hash_index.h"
#include "pr/raw_array.h"

#include "layout/src/layout_fragment.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct LayoutStyles;
struct LayoutTree;

// A box that paints whole in a stacking context (layoutNodePaintsWhole), at its stack level.
struct LayoutStackedBox {
    LayoutNodeIndex node;
    int32_t level;
};

// A stacking context's list: the boxes that paint whole in it and that no stacking context inside it contains, sorted
// by level and then by order-modified document order (CSS2/#elaborate-stacking-contexts). A positioned box at stack
// level auto is one such box, and the boxes that paint whole in it belong to its context's list, after it. The list
// depends only on the box tree and the styles, which layout does not change.
struct LayoutStackingList {
    LayoutNodeIndex context;        // kPrLayoutNodeNone if the list is free
    RawArray<LayoutStackedBox> boxes;
    uint32_t zero;                  // the first box at level 0 or above
    uint32_t version;               // raised when it is found or changes, from the tree's LayoutStacking::versions
    bool stale;                     // true if it must be found again before it is read

    // The container that each box paints in (layoutNodePositioned), with the piece of it that holds the box, in the
    // order of `boxes`, as found for the version `containersVersion` of the list and the placements
    // `containersParented` (LayoutCache::parented).
    RawArray<LayoutContainerAt> containers;
    uint32_t containersVersion;
    uint32_t containersParented;
};

// A copy of a box that paints whole, other than the one that its placement gives (LayoutPlacement): a fixed box that
// repeats on each page, or a box in a table header or footer that repeats in each fragmentainer. Its position is in the
// viewport's content.
struct LayoutRepeat {
    LayoutNodeIndex node;
    PrLayoutVec position;
    const LayoutFragment* fragment; // in the viewport's fragment, which holds it
    LayoutPieceRef holder;          // the nearest piece of a box around the copy that a placement gives
};

// The other copies of a box that paints whole, valid until the next layout or paint.
struct LayoutRepeats {
    const LayoutRepeat* PR_NULLABLE repeats;
    uint32_t count;
};

// A child of a container whose children are in order-modified document order, with its order and its index among its
// siblings in tree order (layoutStackingItemOrder).
struct LayoutOrderedChild {
    int32_t order;
    uint32_t index;
    LayoutNodeIndex node;
};

// Returns the order of a box styled by `style` among its siblings, if it is a child of a flex or grid container
// (css-display-4/#order-property). A box out of flow is not an item, and its order has no effect
// (css-flexbox-1/#abspos-items), so it is 0.
int32_t layoutStackingItemOrder(const LayoutStyles* styles, PrLayoutStyleIndex style);

// The stacking contexts' lists. Each is found when a paint or a hit test first needs it, kept current as the tree
// changes, and found again if stale. Only a box that makes a stacking context holds a list. No change keeps the list of
// other boxes current, so the tree frees a box's list when the box stops making a stacking context
// (layoutStackingContextChanged).
//
// A box that paints whole paints in its list each of its pieces. Its placement gives the first, and the others are in
// the fragments of the roots of fragmentation contexts that layout registers: a paginated root and multi-column
// containers. They are found from those fragments once per layout that changes the fragments, when a walk first needs
// them, at a cost proportional to the fragments that the roots hold.
struct LayoutStacking {
    RawArray<LayoutStackingList> lists;
    RawArray<uint32_t> freeLists;
    HashIndex byContext;                  // `lists` by the context's node
    uint32_t versions;                    // number of list versions given out since the tree was created
    uint32_t listsFound;                  // number of lists found since the last layout or paint began
    RawArray<LayoutStackedBox> moved;     // the boxes a change moves, which each change empties
    RawArray<LayoutOrderedChild> ordered; // scratch for sorting children by order, empty between uses

    RawArray<LayoutNodeIndex> fragmentationRoots; // sorted, and may hold a node that is no longer such a root
    RawArray<LayoutRepeat> repeats;               // sorted by node
    uint32_t repeatsLayout;                       // the LayoutTree::layouts that `repeats` were found at
    bool repeatsFound;
};

// Returns true if the box of `node` paints whole in its stacking context. This is the case for an element or a replaced
// element, other than the root, that layoutPaintsWholeAs says paints whole, and for an inline box that
// layoutInlinePaintsWhole says paints whole. The As form asks this of the box as styled by `style`, as a change to its
// record would leave it.
bool layoutNodePaintsWholeAs(const LayoutTree* tree, LayoutNodeIndex node, PrLayoutStyleIndex style);
bool layoutNodePaintsWhole(const LayoutTree* tree, LayoutNodeIndex node);

// Returns true if a box in the subtree of `node`, other than `node` itself, may paint whole
// (LayoutTreeNode::leadsWhole). If `node` is a stacking context, these are the boxes that its list holds.
bool layoutNodeLeadsWhole(const LayoutTree* tree, LayoutNodeIndex node);

// Returns the stacking context that `node` paints in: its nearest ancestor that makes one, or kPrLayoutNodeNone for the
// root.
LayoutNodeIndex layoutNodeStackingContext(const LayoutTree* tree, LayoutNodeIndex node);

// The boxes of a stacking context's list. They are valid until the next change to the tree. Finding other lists does
// not change the tree.
struct LayoutStackedBoxes {
    const LayoutStackedBox* PR_NULLABLE boxes;
    uint32_t count;
    uint32_t zero;                  // the first box at level 0 or above
    uint32_t version;               // LayoutStackingList::version
};

// Returns the list of the stacking context `context`, finding it if the cache holds none or it is stale. The cost of
// finding it is proportional to the number of boxes in the context's subtree that lead to a box that paints whole
// (LayoutTreeNode::leadsWhole).
LayoutStackedBoxes layoutStackingList(const LayoutTree* tree, LayoutNodeIndex context);

// Returns the container that each box of the list of `context` paints in, with the piece of it that holds the box, in
// the order of its boxes (layoutStackingList), found again only once the list changes or a box comes to be placed in
// another parent (LayoutCache::parented).
const LayoutContainerAt* PR_NULLABLE layoutStackingContainers(const LayoutTree* tree, LayoutNodeIndex context);

// Returns true if the list of `context` that the cache holds is current and is the one found as `version`. A recording
// that painted from that list depends on this.
bool layoutStackingListIs(const LayoutTree* tree, LayoutNodeIndex context, uint32_t version);

// Removes the boxes of the subtree of `node` from the list of the context it paints in. Called because `node` is about
// to be removed, or because a change to its style or its parent's style is about to change which of the boxes paint
// whole, at which levels, and in which contexts. The cost is the number of the subtree's nodes that lead to a box that
// paints whole, plus, for each box removed, the logarithm of the number of boxes in the list.
void layoutStackingRemoving(LayoutTree* tree, LayoutNodeIndex node);

// Inserts the boxes of the subtree of `node` into the list of the context it paints in, each at its place by level and
// tree order. Called after `node` is inserted, or after the change that layoutStackingRemoving was told of is made.
// Marks the boxes around it as leading to it if it paints whole or leads to a box that does.
void layoutStackingInserted(LayoutTree* tree, LayoutNodeIndex node);

// Frees the list of `node` if it no longer makes a stacking context. Called after any change that can decide whether it
// makes one: a change to its style, a change to its parent's style (which decides whether a z-index applies to it and
// whether it is laid out as an inline box), and its insertion under a parent.
void layoutStackingContextChanged(LayoutTree* tree, LayoutNodeIndex node);

// Marks every list stale, because a change of the root makes and unmakes stacking contexts.
void layoutStackingStaleAll(LayoutTree* tree);

// Frees the list of `node`, which is being freed.
void layoutStackingForget(LayoutTree* tree, LayoutNodeIndex node);

// Frees the lists.
void layoutStackingReset(LayoutStacking& stacking);

// Records that `node` is the root of a fragmentation context, whose fragment may hold copies of boxes that paint whole
// other than the ones that their placements give.
void layoutStackingAddFragmentationRoot(LayoutTree* tree, LayoutNodeIndex node);

// Returns the copies of the box `node`, which paints whole, other than the one that its placement gives.
LayoutRepeats layoutRepeatsOf(const LayoutTree* tree, LayoutNodeIndex node);

// The first list that layoutStackingVerify found wrong: the context that holds it, or kPrLayoutNodeNone if every list
// is right, and how it is wrong.
struct LayoutStackingFailure {
    LayoutNodeIndex context;
    const char* PR_NULLABLE problem;
};

// Checks that each list is held by a box that makes a stacking context, and each list that is not stale against finding
// it again from the box tree.
LayoutStackingFailure layoutStackingVerify(const LayoutTree* tree);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
