// Geometry queries: the boxes of a tree's last layout, and hit testing.
//
// A node's boxes are where the last layout placed it (LayoutPlacement), mapped through the boxes that place it: through
// their placements and, in viewport coordinates, through their transforms and scroll offsets. A query's cost grows with
// the depth of its node, and with the number of pieces of an inline box or a text. A hit test enters only the subtrees
// whose area holds the point, and a search for the text nearest a point only those whose text could be nearer than the
// nearest found so far. The tree caches each fragment's areas while it holds the fragment and the effects of the
// fragment's nodes are unchanged.
//
// A walk prunes only with areas in the space of its point: each area that a query compares with the point holds, in the
// coordinates that the query answers in, everything in its subtree that the walk would find there. A point as painted
// takes the areas as painted, through transforms, scroll offsets and the clips of scrollports. A point in layout
// coordinates, which no transform, scroll offset or sticky offset moves and no scrollport clips, takes the areas as
// laid out. An area that no rectangle in the query's space bounds is Warped, and every walk enters it.

#pragma once

#include "pr/layout_query.h"
#include "pr/raw_array.h"

#include "layout/src/layout_fragment.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct LayoutTree;

// The area in which a fragment's subtree can be hit, from its top-left corner (LayoutHitEntry). `laid` is in layout
// coordinates, where its content is as laid out and only the clips that no scroll offset moves cut it: those of boxes
// that only clip, and clip rectangles. `painted` is as painted: through the transforms of the boxes in it that paint
// whole, and cut by every clip, a scroll container's at its scrollport. Neither is moved by the fragment's own
// transform.
struct LayoutHitArea {
    PrLayoutRect laid;
    PrLayoutRect painted;
};

// The hit area of a fragment's subtree that the queries cache, found for the tree's effects epoch `effects`. The
// fragment is the one whose slot names the entry (LayoutFragmentQueried), compared and never read, or null for an entry
// that is free.
struct LayoutHitEntry {
    const LayoutFragment* PR_NULLABLE fragment;
    uint32_t effects;
    LayoutHitArea area;
};

// What the lines of text in a fragment's subtree hold (LayoutTextReach).
enum : uint8_t {
    LayoutTextReachFlag_Horizontal = 1u << 0,  // text whose lines run horizontally
    LayoutTextReachFlag_Vertical = 1u << 1,    // text whose lines run vertically

    // A transform other than a move, or a sticky box, whose space differs from the subtree's in more than an offset
    // that the reach holds as painted.
    LayoutTextReachFlag_Warped = 1u << 2,
};
typedef uint8_t LayoutTextReachFlags;

// The area that the lines of text in a fragment's subtree reach, from its top-left corner, which a search for the text
// nearest a point skips if no text in it can be nearer (prLayoutTextPositionFromPoint). Each line that holds text
// reaches its line box and its text, unclipped. `laid` is in layout coordinates, and `painted` as painted: through the
// transforms of the boxes in it that paint whole, and through every scroll offset that each scroll container in it can
// take. Neither is moved by the fragment's own transform.
struct LayoutTextReach {
    PrLayoutRect laid;
    PrLayoutRect painted;
    LayoutTextReachFlags flags;
};

// The reach of the text of a fragment's subtree that the queries cache, as LayoutHitEntry holds a hit area.
struct LayoutReachEntry {
    const LayoutFragment* PR_NULLABLE fragment;
    uint32_t effects;
    LayoutTextReach reach;
};

// What a query asks of the boxes of a stacking context's list (LayoutListIndex).
enum : uint8_t {
    LayoutListQuery_Hit,            // where they can be hit (hit tests)
    LayoutListQuery_Text,           // where their text reaches (searches for the text nearest a point)
};
typedef uint8_t LayoutListQuery;

// The area of a box of a list, or of some of them, for a query, in the viewport's content as laid out, as a
// LayoutTextReach is: for a hit test, where they can be hit (LayoutHitArea), marked LayoutTextReachFlag_Horizontal; for
// a search for text, where their text reaches. LayoutTextReachFlag_Warped marks an area that does not bound what a walk
// visits, where every query looks.
struct LayoutListArea {
    PrLayoutRect laid;
    PrLayoutRect painted;
    LayoutTextReachFlags flags;
};

// An index of the boxes of a stacking context's list from `first` up to `end` for a query, which a walk that paints the
// list from the containers `base` descends to visit only the boxes it may enter, in the list's order. It is valid for
// the list found as `version`.
//
// A box's area is Warped if the walk may visit it outside its area as placed: if it paints in containers that move from
// where the context places it, or holds a list whose boxes may escape it. The boxes are in leaves of kLayoutListLeaf in
// the list's order, under a complete binary tree whose node holds the union of the areas below it.
struct LayoutListIndex {
    LayoutNodeIndex context;
    uint32_t first;
    uint32_t end;
    LayoutListQuery query;
    uint32_t version;
    RawArray<LayoutContainerAt> base;
    RawArray<LayoutListArea> areas; // of each box, by its index less `first`
    RawArray<LayoutListArea> nodes; // node 1 is the root, and node i has children 2i and 2i + 1
    uint32_t leaves;                // a power of two: leaf k is node `leaves` + k
};

// The boxes of a leaf of a list's index.
constexpr uint32_t kLayoutListLeaf = 8;

struct LayoutInlineShaping;

// The item of a text node in the shaping of its context.
struct LayoutRenderedItem {
    const LayoutInlineShaping* PR_NULLABLE shaping;
    uint32_t item;
};

// The geometry queries' caches.
struct LayoutQueries {
    RawArray<PrLayoutRect> boxes;      // scratch: a query's boxes

    // The hit areas that hit tests found, and the reaches of text that searches for the text nearest a point found, at
    // the slots that their fragments name, and the slots that are free. An entry is valid while its fragment names it
    // and the effects of the tree's nodes are those that it was found for. A fragment that leaves the tree gives up its
    // entries (layoutQueriesRetire).
    RawArray<LayoutHitEntry> hits;
    RawArray<uint32_t> freeHits;
    RawArray<LayoutReachEntry> reaches;
    RawArray<uint32_t> freeReaches;

    // The indexes of the long stacking lists that queries walked, valid while the tree's layout and effects are those
    // they were found for: where the boxes are and how they paint.
    uint32_t listLayouts;
    uint32_t listEffects;
    RawArray<LayoutListIndex> lists;

    // Where each text node's item is, as of the layout `renderedLayouts` counts (prLayoutNodeRenderedText).
    uint32_t renderedLayouts;
    RawArray<LayoutRenderedItem> rendered;     // by LayoutNodeIndex
};

// Returns true if the node is in the tree's last layout: neither it nor any of its ancestors is absent from it, up to a
// root that the layout laid out.
bool layoutNodeLaidOut(const LayoutTree* tree, LayoutNodeIndex node);

// Returns true if the box of the live node `node` is a scroll container: an element other than a document's root
// (layoutIsDocumentRoot), styled as one (layoutIsScrollContainer). The content of a replaced element is not scrolled
// (css-overflow-3/#overflow-control).
bool layoutNodeIsScrollContainer(const LayoutTree* tree, LayoutNodeIndex node);

// Returns the text fragment of the text `node` in the last layout that a caret before `offset` stands in, where
// `affinity` places it (prLayoutNodeTextCaret), or null if the layout drew none of the node's text.
const LayoutFragment* PR_NULLABLE layoutCaretFragment(const LayoutTree* tree, LayoutNodeIndex node, uint32_t offset,
    PrTextAffinity affinity);

// Frees the queries' caches.
void layoutQueriesReset(LayoutQueries& queries);

// Drops the cache entries of the fragments that left the final tree in the tree's last layout (LayoutCache::retired).
void layoutQueriesRetire(LayoutTree* tree);

// Finds the hit areas of the fragments of the tree's last layout that have none current, which are those that the
// layout made, while it has them at hand, so that a hit test does not walk the whole tree to find them.
void layoutQueriesFindHitAreas(LayoutTree* tree);

// Returns true if the placements that the last layout recorded match a fresh recording from its fragments. Writes the
// first node that differs.
bool layoutQueriesVerify(LayoutTree* tree, uint32_t* node);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
