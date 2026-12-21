// Stacking: the lists of the boxes that paint whole in each stacking context, kept on the box tree.

#include "layout/src/layout_stacking.h"

#include "pr/hash_index.h"
#include "pr/mem.h"
#include "pr/search.h"
#include "pr/sort.h"

#include "layout/src/layout_box.h"
#include "layout/src/layout_tree.h"

namespace pr_impl {

namespace {

// Returns the order of the child `node` of a flex or grid container among its siblings (layoutStackingItemOrder). Text
// is in an anonymous item at order 0.
int32_t orderOf(const LayoutTree* tree, LayoutNodeIndex node) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    return layoutKindIsBox(n.kind) ? layoutStackingItemOrder(tree->styles, n.style) : 0;
}

// Returns true if order-modified document order differs from tree order for the children of `node`: `node` lays them
// out as items, and an item has an order other than 0 (css-display-4/#order-modified-document-order).
bool reordersChildren(const LayoutTree* tree, LayoutNodeIndex node) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (!layoutChildrenAreItems(n.children))
        return false;
    for (LayoutNodeIndex child = n.first; child != kPrLayoutNodeNone; child = layoutTreeNode(tree, child).next) {
        if (orderOf(tree, child) != 0)
            return true;
    }
    return false;
}

// Calls `fn` for each child of `node`, in order-modified document order, which is tree order unless reordersChildren.
// Children that are reordered are sorted in `ordered`, past what it holds, which `fn` may use the same way; the call
// leaves `ordered` as it found it.
template <typename Fn>
void eachChild(const LayoutTree* tree, LayoutNodeIndex node, RawArray<LayoutOrderedChild>& ordered, Fn fn) {
    if (!reordersChildren(tree, node)) {
        for (LayoutNodeIndex child = layoutTreeNode(tree, node).first; child != kPrLayoutNodeNone;
                child = layoutTreeNode(tree, child).next)
            fn(child);
        return;
    }
    uint32_t start = ordered.count;
    for (LayoutNodeIndex child = layoutTreeNode(tree, node).first; child != kPrLayoutNodeNone;
            child = layoutTreeNode(tree, child).next)
        ordered.push(LayoutOrderedChild{orderOf(tree, child), ordered.count - start, child});
    uint32_t end = ordered.count;
    sortItems(Span<LayoutOrderedChild>{ordered.data + start, end - start},
        [](const LayoutOrderedChild& a, const LayoutOrderedChild& b) {
            return a.order < b.order || (a.order == b.order && a.index < b.index);
        });
    for (uint32_t i = start; i < end; ++i)
        fn(ordered.data[i].node);
    ordered.count = start;
}

// Appends to `out` the boxes in the subtree of `node` that paint whole in the stacking context that `node` paints in,
// in order-modified document order: `node` if it paints whole, and the boxes inside it unless it makes a stacking
// context of its own. A node absent from the final tree, and everything it holds, contributes none (layoutIsAbsent). A
// fresh search also visits the nodes that do not lead to a box that paints whole. `ordered` is scratch for eachChild.
void collect(const LayoutTree* tree, LayoutNodeIndex node, bool fresh, RawArray<LayoutStackedBox>& out,
        RawArray<LayoutOrderedChild>& ordered) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if ((!fresh && !n.leadsWhole) || n.kind == PrLayoutNodeKind_Text || n.kind == PrLayoutNodeKind_LineBreak ||
            layoutIsAbsent(tree, node))
        return;
    if (layoutNodePaintsWhole(tree, node))
        out.push(LayoutStackedBox{node, layoutStackLevel(tree, node)});
    if (layoutIsStackingContext(tree, node))
        return;
    eachChild(tree, node, ordered, [&](LayoutNodeIndex child) { collect(tree, child, fresh, out, ordered); });
}

// A box found for a list, with its position in tree order among the list's boxes.
struct FoundBox {
    LayoutStackedBox box;
    uint32_t order;
};

// Sets `out` to the list of the stacking context `context`, found from the box tree. `ordered` is scratch for
// eachChild.
void findList(const LayoutTree* tree, LayoutNodeIndex context, bool fresh, RawArray<LayoutStackedBox>& out, uint32_t* zero,
        RawArray<LayoutOrderedChild>& ordered) {
    out.clear();
    eachChild(tree, context, ordered, [&](LayoutNodeIndex child) { collect(tree, child, fresh, out, ordered); });
    RawArray<FoundBox> found;
    for (uint32_t i = 0; i < out.count; ++i)
        found.push(FoundBox{out.data[i], i});
    sortItems(found.span(), [](const FoundBox& a, const FoundBox& b) {
        return a.box.level < b.box.level || (a.box.level == b.box.level && a.order < b.order);
    });
    for (uint32_t i = 0; i < found.count; ++i)
        out.data[i] = found.data[i].box;
    found.reset();
    *zero = partitionPoint(0, out.count, [&](uint32_t i) { return out.data[i].level < 0; });
}

// Returns the index of the list of `context`, or kHashMissing.
uint32_t listAt(const LayoutStacking& s, LayoutNodeIndex context) {
    return s.byContext.find(KeyIndex::hashOf(context), [&](uint32_t i) { return s.lists.data[i].context == context; });
}

// Frees the list at `at`.
void dropList(LayoutStacking& s, uint32_t at) {
    LayoutStackingList& list = s.lists.data[at];
    s.byContext.erase(KeyIndex::hashOf(list.context), at);
    list.context = kPrLayoutNodeNone;
    list.boxes.clear();
    list.containers.clear();
    s.freeLists.push(at);
}

// Returns the depth of `node` in the box tree: 0 for a node with no parent.
uint32_t depthOf(const LayoutTree* tree, LayoutNodeIndex node) {
    uint32_t depth = 0;
    for (LayoutNodeIndex at = layoutTreeNode(tree, node).parent; at != kPrLayoutNodeNone; at =
            layoutTreeNode(tree, at).parent)
        ++depth;
    return depth;
}

// Returns true if `a` precedes `b` in order-modified document order, given that both are in one tree
// (css-flexbox-2/#painting, css-grid-1/#z-order). The cost is their depths plus the siblings between their subtrees,
// walked from both ends.
bool orderModifiedBefore(const LayoutTree* tree, LayoutNodeIndex a, LayoutNodeIndex b) {
    if (a == b)
        return false;
    uint32_t da = depthOf(tree, a);
    uint32_t db = depthOf(tree, b);
    for (; da > db; --da) {
        a = layoutTreeNode(tree, a).parent;
        if (a == b)
            return false;
    }
    for (; db > da; --db) {
        b = layoutTreeNode(tree, b).parent;
        if (b == a)
            return true;
    }
    while (layoutTreeNode(tree, a).parent != layoutTreeNode(tree, b).parent) {
        a = layoutTreeNode(tree, a).parent;
        b = layoutTreeNode(tree, b).parent;
    }
    // Sibling items with different orders sort by order. Otherwise, each sibling walks forward from its own position
    // until it meets the other or ends.
    LayoutNodeIndex parent = layoutTreeNode(tree, a).parent;
    if (parent != kPrLayoutNodeNone && layoutChildrenAreItems(layoutTreeNode(tree, parent).children)) {
        int32_t orderA = orderOf(tree, a);
        int32_t orderB = orderOf(tree, b);
        if (orderA != orderB)
            return orderA < orderB;
    }
    for (LayoutNodeIndex x = a, y = b;;) {
        x = layoutTreeNode(tree, x).next;
        if (x == b || y == kPrLayoutNodeNone)
            return true;
        y = layoutTreeNode(tree, y).next;
        if (y == a || x == kPrLayoutNodeNone)
            return false;
    }
}

// Returns the index in `list` at which the box `node` at `level` is or would go: after the boxes at lower levels, and
// after those at its level that precede it in order-modified document order.
uint32_t placeOf(const LayoutTree* tree, const LayoutStackingList& list, LayoutNodeIndex node, int32_t level) {
    const LayoutStackedBox* boxes = list.boxes.data;
    uint32_t first = partitionPoint(0, list.boxes.count, [&](uint32_t i) { return boxes[i].level < level; });
    uint32_t end = partitionPoint(first, list.boxes.count, [&](uint32_t i) { return boxes[i].level == level; });
    return partitionPoint(first, end, [&](uint32_t i) { return orderModifiedBefore(tree, boxes[i].node, node); });
}

// Returns the list of the context that `node` paints in if the cache holds it current, and null otherwise. A stale list
// is found again whole, and a list that is not held is found when it is first read.
LayoutStackingList* PR_NULLABLE heldListAround(LayoutTree* tree, LayoutNodeIndex node) {
    LayoutStacking& s = tree->stacking;
    if (s.lists.count == 0)
        return nullptr;
    LayoutNodeIndex context = layoutNodeStackingContext(tree, node);
    uint32_t at = context != kPrLayoutNodeNone ? listAt(s, context) : kHashMissing;
    return at != kHashMissing && !s.lists.data[at].stale ? &s.lists.data[at] : nullptr;
}

// Sets which box of `list` is the first at level 0 or above, and gives the list a new version.
void listChanged(LayoutStacking& s, LayoutStackingList& list) {
    list.zero = partitionPoint(0, list.boxes.count, [&](uint32_t i) { return list.boxes.data[i].level < 0; });
    list.version = ++s.versions;
}

// Appends to `out` the copies of boxes that paint whole in `fragment`, which is at `at` in the viewport's content,
// other than the ones that their placements give. The pieces of a box after a fragmentation break are not copies: its
// placements give them (layoutCacheSplits). Returns the piece of a box that `fragment` is, if a placement gives it
// (LayoutPlacement, layoutCacheSplits), and otherwise one with no box.
LayoutPieceRef placedPiece(const LayoutTree* tree, const LayoutFragment* fragment) {
    LayoutNodeIndex node = fragment->node;
    if (node == kPrLayoutNodeNone || node >= tree->cache.placements.count)
        return LayoutPieceRef{kPrLayoutNodeNone, 0};
    if (layoutCachePlaced(tree->cache, node) == fragment)
        return LayoutPieceRef{node, 0};
    uint32_t piece = layoutCacheSplitOf(tree->cache, node, fragment);
    return LayoutPieceRef{piece != 0 ? node : kPrLayoutNodeNone, piece};
}

// Appends to `out` the copies of boxes that paint whole in `fragment`, which is at `at` in the viewport's content,
// other than the ones that their placements give. The pieces of a box after a fragmentation break are not copies: its
// placements give them (layoutCacheSplits). `holder` is the nearest piece around `fragment`, itself included, that a
// placement gives.
void collectRepeats(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutVec at, LayoutPieceRef holder,
        RawArray<LayoutRepeat>& out) {
    for (uint32_t i = 0; i < fragment->childCount; ++i) {
        const LayoutChild& child = fragment->children[i];
        const LayoutFragment* c = child.fragment;
        PrLayoutVec position = at + child.offset;
        bool box = c->kind == LayoutFragmentKind_Box || c->kind == LayoutFragmentKind_Replaced;
        if (box && c->node != kPrLayoutNodeNone && (c->flags & LayoutFragmentFlag_Continuation) == 0 &&
                layoutNodePaintsWhole(tree, c->node)) {
            bool placed = layoutCachePlaced(tree->cache, c->node) == c && layoutBoxPositioned(tree, c->node).position == position;
            if (!placed)
                out.push(LayoutRepeat{c->node, position, c, holder});
        }
        if (c->childCount != 0) {
            LayoutPieceRef inner = placedPiece(tree, c);
            collectRepeats(tree, c, position, inner.box != kPrLayoutNodeNone ? inner : holder, out);
        }
    }
}

// Finds the copies of the tree's boxes that paint whole, other than the ones that their placements give, from the
// fragments of the roots of fragmentation contexts that are placed. A root inside another is found twice, and its
// copies once.
void findRepeats(const LayoutTree* tree) {
    LayoutStacking& stacking = tree->stacking;
    stacking.repeats.clear();
    RawArray<LayoutNodeIndex>& roots = stacking.fragmentationRoots;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < roots.count; ++i) {
        LayoutNodeIndex root = roots.data[i];
        const LayoutFragment* fragment = root < tree->cache.placements.count ? layoutCachePlaced(tree->cache, root) : nullptr;
        if (fragment == nullptr)
            continue;
        roots.data[kept++] = root;
        collectRepeats(tree, fragment, layoutBoxPositioned(tree, root).position, LayoutPieceRef{root, 0},
            stacking.repeats);
    }
    roots.count = kept;
    RawArray<LayoutRepeat>& repeats = stacking.repeats;
    sortItems(repeats.span(), [](const LayoutRepeat& a, const LayoutRepeat& b) {
        if (a.node != b.node)
            return a.node < b.node;
        if (a.position.y != b.position.y)
            return a.position.y < b.position.y;
        if (a.position.x != b.position.x)
            return a.position.x < b.position.x;
        return a.fragment < b.fragment;
    });
    uint32_t unique = 0;
    for (uint32_t i = 0; i < repeats.count; ++i) {
        const LayoutRepeat& p = repeats.data[i];
        if (unique != 0) {
            const LayoutRepeat& q = repeats.data[unique - 1];
            if (q.node == p.node && q.position == p.position && q.fragment == p.fragment)
                continue;
        }
        repeats.data[unique++] = p;
    }
    repeats.count = unique;
    stacking.repeatsLayout = tree->layouts;
    stacking.repeatsFound = true;
}

// Returns the container that the box `node` of a stacking list paints in, with the piece of it that holds the box.
LayoutContainerAt containerOf(const LayoutTree* tree, LayoutNodeIndex node) {
    LayoutPositioned p = layoutIsInlineBox(tree, node) ? layoutNodePositioned(tree, node) : layoutBoxPositioned(tree, node);
    return LayoutContainerAt{p.container, p.containerPiece};
}

} // namespace

int32_t layoutStackingItemOrder(const LayoutStyles* styles, PrLayoutStyleIndex style) {
    return layoutStyleTraits(styles, style).positioned ? 0 : layoutFlexStyle(styles, style).order;
}

bool layoutNodePaintsWholeAs(const LayoutTree* tree, LayoutNodeIndex node, PrLayoutStyleIndex style) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (!layoutKindIsBox(n.kind) || n.parent == kPrLayoutNodeNone ||
            !layoutStyleTraits(tree->styles, style).mayPaintWhole)
        return false;
    if (layoutIsInlineBoxAs(tree, node, style))
        return layoutInlinePaintsWhole(tree->styles, style);
    return layoutPaintsWholeAs(tree, node, style);
}

bool layoutNodePaintsWhole(const LayoutTree* tree, LayoutNodeIndex node) {
    return layoutNodePaintsWholeAs(tree, node, layoutTreeNode(tree, node).style);
}

bool layoutNodeLeadsWhole(const LayoutTree* tree, LayoutNodeIndex node) {
    for (LayoutNodeIndex child = layoutTreeNode(tree, node).first; child != kPrLayoutNodeNone;
            child = layoutTreeNode(tree, child).next) {
        if (layoutTreeNode(tree, child).leadsWhole)
            return true;
    }
    return false;
}

LayoutNodeIndex layoutNodeStackingContext(const LayoutTree* tree, LayoutNodeIndex node) {
    for (LayoutNodeIndex at = layoutTreeNode(tree, node).parent; at != kPrLayoutNodeNone; at =
            layoutTreeNode(tree, at).parent) {
        if (layoutIsStackingContext(tree, at))
            return at;
    }
    return kPrLayoutNodeNone;
}

LayoutStackedBoxes layoutStackingList(const LayoutTree* tree, LayoutNodeIndex context) {
    LayoutStacking& s = tree->stacking;
    uint32_t at = listAt(s, context);
    if (at == kHashMissing) {
        if (s.freeLists.count != 0) {
            at = s.freeLists.last();
            s.freeLists.pop();
        } else {
            at = s.lists.count;
            s.lists.emplace() = LayoutStackingList{};
        }
        s.lists.data[at].context = context;
        s.lists.data[at].stale = true;
        s.byContext.insert(KeyIndex::hashOf(context), at);
    }
    LayoutStackingList& list = s.lists.data[at];
    if (list.stale) {
        findList(tree, context, false, list.boxes, &list.zero, s.ordered);
        list.stale = false;
        list.version = ++s.versions;
        ++s.listsFound;
    }
    return LayoutStackedBoxes{list.boxes.data, list.boxes.count, list.zero, list.version};
}

const LayoutContainerAt* PR_NULLABLE layoutStackingContainers(const LayoutTree* tree, LayoutNodeIndex context) {
    layoutStackingList(tree, context);
    LayoutStackingList& list = tree->stacking.lists.data[listAt(tree->stacking, context)];
    if (list.containersVersion != list.version || list.containersParented != tree->cache.parented ||
            list.containers.count != list.boxes.count) {
        list.containers.resize(list.boxes.count);
        // A box that sticks, or is in a tree with a sticky box, or an inline box, finds its container from its own
        // placement. Any other box paints in the piece of its parent that holds it if the parent clips, and otherwise
        // in the container of that piece, which the boxes placed in one piece of a parent, as a list's boxes often are,
        // find once.
        bool sticks = tree->styles->stickyGroups != 0;
        LayoutPlacement seen{.parent = kPrLayoutNodeNone};
        LayoutContainerAt containerSeen{kLayoutContainerViewport, 0};
        for (uint32_t i = 0; i < list.boxes.count; ++i) {
            LayoutNodeIndex node = list.boxes.data[i].node;
            LayoutPlacement placement = layoutCachePlacement(tree->cache, node);
            if (sticks || placement.parent == kPrLayoutNodeNone || layoutIsInlineBox(tree, node)) {
                list.containers.data[i] = containerOf(tree, node);
                continue;
            }
            if (placement.parent != seen.parent || placement.piece != seen.piece) {
                seen = placement;
                containerSeen = LayoutContainerAt{placement.parent, placement.piece};
                if (!layoutNodeClips(tree, placement.parent))
                    containerSeen = layoutBoxContainerAt(tree, placement.parent, placement.piece);
            }
            list.containers.data[i] = containerSeen;
        }
        list.containersVersion = list.version;
        list.containersParented = tree->cache.parented;
    }
    return list.containers.data;
}

bool layoutStackingListIs(const LayoutTree* tree, LayoutNodeIndex context, uint32_t version) {
    uint32_t at = listAt(tree->stacking, context);
    return at != kHashMissing && !tree->stacking.lists.data[at].stale && tree->stacking.lists.data[at].version == version;
}

void layoutStackingRemoving(LayoutTree* tree, LayoutNodeIndex node) {
    LayoutStackingList* list = heldListAround(tree, node);
    if (list == nullptr || !tree->nodes.data[node].leadsWhole)
        return;
    LayoutStacking& s = tree->stacking;
    s.moved.clear();
    collect(tree, node, false, s.moved, s.ordered);
    for (uint32_t i = 0; i < s.moved.count; ++i) {
        const LayoutStackedBox& box = s.moved.data[i];
        uint32_t at = placeOf(tree, *list, box.node, box.level);
        // A current list holds every box that the tree says paints whole in it. A list that does not is found again.
        bool held = at != list->boxes.count && list->boxes.data[at].node == box.node;
        PR_ASSERT(held);
        if (!held) {
            list->stale = true;
            return;
        }
        list->boxes.erase(at);
    }
    if (s.moved.count != 0)
        listChanged(s, *list);
}

void layoutStackingInserted(LayoutTree* tree, LayoutNodeIndex node) {
    LayoutStacking& s = tree->stacking;
    LayoutTreeNode& n = tree->nodes.data[node];
    // The marks are a superset of the boxes that paint whole, and the record's traits alone decide them.
    if (layoutKindIsBox(n.kind) && layoutStyleTraits(tree->styles, n.style).mayPaintWhole)
        n.leadsWhole = true;
    // A node that leads to no box that paints whole is in no list, and changes none.
    if (!n.leadsWhole)
        return;
    // Its ancestors also lead to it. They are marked up to the first ancestor that is already marked, whose own
    // ancestors are marked too.
    for (LayoutNodeIndex at = n.parent; at != kPrLayoutNodeNone && !tree->nodes.data[at].leadsWhole;
            at = tree->nodes.data[at].parent)
        tree->nodes.data[at].leadsWhole = true;
    LayoutStackingList* list = heldListAround(tree, node);
    if (list == nullptr)
        return;
    s.moved.clear();
    collect(tree, node, false, s.moved, s.ordered);
    for (uint32_t i = 0; i < s.moved.count; ++i) {
        const LayoutStackedBox& box = s.moved.data[i];
        list->boxes.insert(placeOf(tree, *list, box.node, box.level), box);
    }
    if (s.moved.count != 0)
        listChanged(s, *list);
}

void layoutStackingContextChanged(LayoutTree* tree, LayoutNodeIndex node) {
    // If no list is held, as while a tree is built, there is none to free.
    if (tree->stacking.lists.count == 0 || layoutIsStackingContext(tree, node))
        return;
    uint32_t at = listAt(tree->stacking, node);
    if (at != kHashMissing)
        dropList(tree->stacking, at);
}

void layoutStackingStaleAll(LayoutTree* tree) {
    for (uint32_t i = 0; i < tree->stacking.lists.count; ++i)
        tree->stacking.lists.data[i].stale = true;
}

void layoutStackingForget(LayoutTree* tree, LayoutNodeIndex node) {
    if (tree->stacking.lists.count == 0)
        return;
    uint32_t at = listAt(tree->stacking, node);
    if (at != kHashMissing)
        dropList(tree->stacking, at);
}

void layoutStackingReset(LayoutStacking& stacking) {
    for (uint32_t i = 0; i < stacking.lists.count; ++i) {
        stacking.lists.data[i].boxes.reset();
        stacking.lists.data[i].containers.reset();
    }
    stacking.lists.reset();
    stacking.freeLists.reset();
    stacking.byContext.reset();
    stacking.moved.reset();
    stacking.ordered.reset();
    stacking.fragmentationRoots.reset();
    stacking.repeats.reset();
    stacking.repeatsFound = false;
}

void layoutStackingAddFragmentationRoot(LayoutTree* tree, LayoutNodeIndex node) {
    RawArray<LayoutNodeIndex>& roots = tree->stacking.fragmentationRoots;
    uint32_t at = 0;
    uint32_t end = roots.count;
    while (at < end) {
        uint32_t mid = at + (end - at) / 2;
        if (roots.data[mid] < node)
            at = mid + 1;
        else
            end = mid;
    }
    if (at < roots.count && roots.data[at] == node)
        return;
    roots.push(node);
    for (uint32_t i = roots.count - 1; i > at; --i)
        roots.data[i] = roots.data[i - 1];
    roots.data[at] = node;
    tree->stacking.repeatsFound = false;
}

LayoutRepeats layoutRepeatsOf(const LayoutTree* tree, LayoutNodeIndex node) {
    LayoutStacking& stacking = tree->stacking;
    if (stacking.fragmentationRoots.count == 0)
        return LayoutRepeats{};
    if (!stacking.repeatsFound || stacking.repeatsLayout != tree->layouts)
        findRepeats(tree);
    const RawArray<LayoutRepeat>& repeats = stacking.repeats;
    uint32_t at = 0;
    uint32_t end = repeats.count;
    while (at < end) {
        uint32_t mid = at + (end - at) / 2;
        if (repeats.data[mid].node < node)
            at = mid + 1;
        else
            end = mid;
    }
    uint32_t stop = at;
    while (stop < repeats.count && repeats.data[stop].node == node)
        ++stop;
    return LayoutRepeats{repeats.data + at, stop - at};
}

LayoutStackingFailure layoutStackingVerify(const LayoutTree* tree) {
    const LayoutStacking& stacking = tree->stacking;
    RawArray<LayoutStackedBox> boxes;
    RawArray<LayoutOrderedChild> ordered;
    LayoutStackingFailure failure{.context = kPrLayoutNodeNone};
    for (uint32_t i = 0; i < stacking.lists.count && failure.context == kPrLayoutNodeNone; ++i) {
        const LayoutStackingList& list = stacking.lists.data[i];
        if (list.context == kPrLayoutNodeNone || !tree->nodes.data[list.context].live)
            continue;
        if (!layoutIsStackingContext(tree, list.context)) {
            failure = {list.context, "a box that makes no stacking context holds a stacking list"};
            continue;
        }
        if (list.stale)
            continue;
        uint32_t zero = 0;
        findList(tree, list.context, true, boxes, &zero, ordered);
        if (boxes.count != list.boxes.count || zero != list.zero ||
                !prMemEquals(boxes.data, list.boxes.data, sizeof(LayoutStackedBox) * boxes.count)) {
            failure = {list.context, "the cached stacking list differs from finding it again"};
            continue;
        }
        if (list.containersVersion != list.version || list.containersParented != tree->cache.parented)
            continue;
        for (uint32_t k = 0; k < list.boxes.count && failure.context == kPrLayoutNodeNone; ++k) {
            if (containerOf(tree, list.boxes.data[k].node) != list.containers.data[k])
                failure = {list.context, "a cached container of a box of the stacking list differs from its placements"};
        }
    }
    boxes.reset();
    ordered.reset();
    return failure;
}

} // namespace pr_impl
