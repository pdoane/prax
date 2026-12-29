// Geometry queries: the boxes of a tree's last layout, from where layout placed them, and hit testing.

#include "layout/src/layout_query.h"

#include "pr/mem.h"
#include "pr/perf.h"
#include "pr/search.h"
#include "pr/sort.h"
#include "pr/text_buffer.h"
#include "pr/unicode_bidi.h"
#include "pr/unicode_grapheme.h"

#include "layout/src/layout_cache.h"
#include "layout/src/layout_clamp.h"
#include "layout/src/layout_effects.h"
#include "layout/src/layout_shaping.h"
#include "layout/src/layout_sticky.h"
#include "layout/src/layout_text_position.h"
#include "layout/src/layout_walk.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Hit areas

// Returns the entry of `entries` that `fragment`'s slot `slot` names if it is current at the effects epoch `effects`,
// or null (LayoutFragmentQueried).
template <typename Entry>
const Entry* PR_NULLABLE cachedEntry(const RawArray<Entry>& entries, const LayoutFragment* fragment, uint32_t slot,
        uint32_t effects) {
    if (slot == 0 || slot > entries.count)
        return nullptr;
    const Entry& entry = entries.data[slot - 1];
    return entry.fragment == fragment && entry.effects == effects ? &entry : nullptr;
}

// Returns the entry of `entries` for `fragment`, whose slot is `slot`: the one that the slot names, or a free one that
// the slot then names.
template <typename Entry>
Entry& entryFor(RawArray<Entry>& entries, RawArray<uint32_t>& free, const LayoutFragment* fragment, uint32_t& slot) {
    if (slot != 0 && slot <= entries.count && entries.data[slot - 1].fragment == fragment)
        return entries.data[slot - 1];
    uint32_t at = 0;
    if (free.count != 0) {
        at = free.last();
        free.pop();
    } else {
        at = entries.count;
        entries.emplace();
    }
    slot = at + 1;
    entries.data[at].fragment = fragment;
    return entries.data[at];
}

// Frees the entry of `entries` that the slot `slot` of the fragment `fragment` named as it left the tree, if the
// fragment holds it still. The fragment may be freed, and is only compared.
template <typename Entry>
void freeEntry(RawArray<Entry>& entries, RawArray<uint32_t>& free, const LayoutFragment* fragment, uint32_t slot) {
    if (slot == 0 || slot > entries.count || entries.data[slot - 1].fragment != fragment)
        return;
    entries.data[slot - 1].fragment = nullptr;
    free.push(slot - 1);
}

LayoutHitArea placedHitArea(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutVec offset);

// Returns `bounds` cut by the clips of `fragment`, whose own box is `own`: in each axis that it clips, at its overflow
// clip edge, which may reach past the box, if `axes`, and to its clip rectangle if it has one. The box stays in its own
// bounds.
PrLayoutRect hitClipped(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutRect own, PrLayoutRect bounds,
        bool axes) {
    LayoutClips clips = layoutFragmentClips(tree, fragment);
    if (axes && (clips.x || clips.y)) {
        PrLayoutRect edge = layoutOverflowClipEdge(tree, fragment, kLayoutVecZero);
        if (clips.x) {
            bounds.left = layoutUnitMin(own.left, layoutUnitMax(bounds.left, edge.left));
            bounds.right = layoutUnitMax(own.right, layoutUnitMin(bounds.right, edge.right));
        }
        if (clips.y) {
            bounds.top = layoutUnitMin(own.top, layoutUnitMax(bounds.top, edge.top));
            bounds.bottom = layoutUnitMax(own.bottom, layoutUnitMin(bounds.bottom, edge.bottom));
        }
    }
    if (layoutFragmentClipped(tree, fragment))
        bounds = layoutRectUnion(own, layoutRectIntersect(bounds, layoutClipRect(tree, fragment->node, own)));
    return bounds;
}

// Returns the area in which a fragment's subtree can be hit, from its top-left corner (LayoutHitArea): its own box, and
// the areas that its descendants reach. The area is cached while the effects of its nodes are the ones it was found
// for, and while the tree holds the fragment, which is immutable.
LayoutHitArea hitArea(const LayoutTree* tree, const LayoutFragment* fragment) {
    PrLayoutRect own = layoutRectAt(kLayoutVecZero, fragment->extent);
    if (fragment->childCount == 0)
        return LayoutHitArea{own, own};
    LayoutQueries& queries = tree->queries;
    if (const LayoutHitEntry* cached = cachedEntry(queries.hits, fragment, fragment->queried.hit, tree->effects))
        return cached->area;
    LayoutHitArea area{own, own};
    for (uint32_t i = 0; i < fragment->childCount; ++i) {
        const LayoutChild& child = fragment->children[i];
        if (layoutFragmentIsPoint(child.fragment))
            continue;
        LayoutHitArea placed = placedHitArea(tree, child.fragment, child.offset);
        area.laid = layoutRectUnion(area.laid, placed.laid);
        area.painted = layoutRectUnion(area.painted, placed.painted);
    }
    // A scroll container's content is cut at its scrollport as painted, but no scroll offset moves it as laid out,
    // where any of it may come into the scrollport, and the container is hit over its scrollable overflow.
    bool scrolls = layoutFragmentScrolls(tree, fragment);
    if (scrolls)
        area.laid = layoutRectUnion(area.laid, fragment->overflow);
    area.laid = hitClipped(tree, fragment, own, area.laid, !scrolls);
    area.painted = hitClipped(tree, fragment, own, area.painted, true);
    // The children's areas may have grown the entries, so the fragment's entry is found once they are in.
    LayoutHitEntry& entry = entryFor(queries.hits, queries.freeHits, fragment, fragment->queried.hit);
    entry.effects = tree->effects;
    entry.area = area;
    return area;
}

// Returns the area in which a fragment's subtree can be hit, at `offset` in its parent. If the fragment paints whole,
// the area as painted passes through its own transform, which its parent's walk applies around it.
LayoutHitArea placedHitArea(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutVec offset) {
    LayoutHitArea area = hitArea(tree, fragment);
    area.laid = layoutRectMoved(area.laid, offset);
    area.painted = layoutRectMoved(area.painted, offset);
    if (fragment->kind != LayoutFragmentKind_Box || !layoutFragmentPaintsWhole(tree, fragment))
        return area;
    PrLayoutStyleIndex style = layoutTreeNode(tree, fragment->node).style;
    if (!layoutStyleTraits(tree->styles, style).transforms)
        return area;
    PrDMatrix3 plane = layoutBoxPlane(tree, fragment, offset, nullptr);
    PrDAffine2 affine{};
    if (prDAffine2FromDMatrix3(&plane, &affine))
        area.painted = layoutRectMapped(affine, area.painted);
    else
        area.painted = layoutRectProjected(plane, area.painted);
    return area;
}

// ---------------------------------------------------------------------------------------------------------------------
// Text reaches

LayoutTextReach placedTextReach(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutVec offset);

// Adds `rect`, in both coordinates, to `reach`.
void reachOver(LayoutTextReach& reach, PrLayoutRect laid, PrLayoutRect painted) {
    bool empty = (reach.flags & (LayoutTextReachFlag_Horizontal | LayoutTextReachFlag_Vertical)) == 0;
    reach.laid = empty ? laid : layoutRectUnion(reach.laid, laid);
    reach.painted = empty ? painted : layoutRectUnion(reach.painted, painted);
}

// Adds the reach of a child to `reach`.
void reachOver(LayoutTextReach& reach, const LayoutTextReach& child) {
    if ((child.flags & (LayoutTextReachFlag_Horizontal | LayoutTextReachFlag_Vertical)) == 0)
        return;
    reachOver(reach, child.laid, child.painted);
    reach.flags |= child.flags;
}

// Finds the reach of the text of a line at its top-left corner: its line box and each text fragment on it, and the
// reaches of the atomic inlines on it.
LayoutTextReach lineTextReach(const LayoutTree* tree, const LayoutFragment* line) {
    LayoutTextReach reach{};
    PrLayoutRect box = layoutRectAt(kLayoutVecZero, line->extent);
    for (uint32_t i = 0; i < line->childCount; ++i) {
        const LayoutChild& child = line->children[i];
        const LayoutFragment* c = child.fragment;
        if (c->kind != LayoutFragmentKind_Text) {
            if (!layoutFragmentIsPoint(c))
                reachOver(reach, placedTextReach(tree, c, child.offset));
            continue;
        }
        PrLayoutRect rect = layoutRectUnion(box, layoutRectAt(child.offset, c->extent));
        bool vertical = layoutStyleTraits(tree->styles, layoutFragmentStyle(tree, c)).vertical;
        reachOver(reach, rect, rect);
        reach.flags |= vertical ? LayoutTextReachFlag_Vertical : LayoutTextReachFlag_Horizontal;
        // A sticky inline box around the text moves it as painted.
        if (c->node != kPrLayoutNodeNone && layoutStickyInlineAround(tree, c->node) != kPrLayoutNodeNone)
            reach.flags |= LayoutTextReachFlag_Warped;
    }
    return reach;
}

// Returns the reach of the text of a fragment's subtree, from its top-left corner, not moved by its own transform. A
// scroll container's content reaches as far as every scroll offset that the container can take moves it, as painted.
LayoutTextReach textReach(const LayoutTree* tree, const LayoutFragment* fragment) {
    if (fragment->childCount == 0)
        return LayoutTextReach{};
    LayoutQueries& queries = tree->queries;
    if (const LayoutReachEntry* cached = cachedEntry(queries.reaches, fragment, fragment->queried.reach, tree->effects))
        return cached->reach;
    LayoutTextReach reach{};
    if (fragment->kind == LayoutFragmentKind_Line) {
        reach = lineTextReach(tree, fragment);
    } else {
        for (uint32_t i = 0; i < fragment->childCount; ++i) {
            const LayoutChild& child = fragment->children[i];
            if (!layoutFragmentIsPoint(child.fragment))
                reachOver(reach, placedTextReach(tree, child.fragment, child.offset));
        }
    }
    if (fragment->kind == LayoutFragmentKind_Box && fragment->node != kPrLayoutNodeNone &&
            layoutFragmentScrolls(tree, fragment) && (reach.flags & ~LayoutTextReachFlag_Warped) != 0) {
        const PrLayoutBoxStyle& box = layoutBoxStyle(tree->styles, layoutTreeNode(tree, fragment->node).style);
        PrLayoutRect padding = layoutPaddingBox(tree, fragment, box);
        PrLayoutVec port{layoutRectWidth(padding), layoutRectHeight(padding)};
        PrLayoutRect range = layoutBoxScrollRange(box, port, layoutScrollContent(tree, fragment, box));
        PrLayoutRect& painted = reach.painted;
        painted = PrLayoutRect{
            .left = painted.left - range.right,
            .top = painted.top - range.bottom,
            .right = painted.right - range.left,
            .bottom = painted.bottom - range.top,
        };
    }
    LayoutReachEntry& entry = entryFor(queries.reaches, queries.freeReaches, fragment, fragment->queried.reach);
    entry.effects = tree->effects;
    entry.reach = reach;
    return reach;
}

// Returns the reach of the text of a fragment's subtree at `offset` in its parent. As painted, the reach passes through
// the fragment's own transform if it paints whole, which its parent's walk applies around it, and a transform other
// than a move warps it, as a sticky box does.
LayoutTextReach placedTextReach(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutVec offset) {
    LayoutTextReach reach = textReach(tree, fragment);
    if ((reach.flags & (LayoutTextReachFlag_Horizontal | LayoutTextReachFlag_Vertical)) == 0)
        return reach;
    reach.laid = layoutRectMoved(reach.laid, offset);
    reach.painted = layoutRectMoved(reach.painted, offset);
    if (fragment->kind != LayoutFragmentKind_Box || fragment->node == kPrLayoutNodeNone)
        return reach;
    if (layoutNodeSticks(tree, fragment->node))
        reach.flags |= LayoutTextReachFlag_Warped;
    PrLayoutStyleIndex style = layoutTreeNode(tree, fragment->node).style;
    if (!layoutFragmentPaintsWhole(tree, fragment) || !layoutStyleTraits(tree->styles, style).transforms)
        return reach;
    PrDMatrix3 plane = layoutBoxPlane(tree, fragment, offset, nullptr);
    PrDAffine2 affine{};
    if (!prDAffine2FromDMatrix3(&plane, &affine)) {
        reach.painted = layoutRectProjected(plane, reach.painted);
        reach.flags |= LayoutTextReachFlag_Warped;
        return reach;
    }
    reach.painted = layoutRectMapped(affine, reach.painted);
    if (affine.a != 1 || affine.b != 0 || affine.c != 0 || affine.d != 1)
        reach.flags |= LayoutTextReachFlag_Warped;
    return reach;
}

// ---------------------------------------------------------------------------------------------------------------------
// List indexes

// Returns the area of a fragment's subtree at `offset` in its parent for `query`.
LayoutListArea listArea(const LayoutTree* tree, LayoutListQuery query, const LayoutFragment* fragment, PrLayoutVec offset) {
    if (query == LayoutListQuery_Hit) {
        LayoutHitArea area = placedHitArea(tree, fragment, offset);
        return LayoutListArea{area.laid, area.painted, LayoutTextReachFlag_Horizontal};
    }
    LayoutTextReach reach = placedTextReach(tree, fragment, offset);
    return LayoutListArea{reach.laid, reach.painted, reach.flags};
}

// Adds `area` to `to`.
void listAreaOver(LayoutListArea& to, const LayoutListArea& area) {
    constexpr LayoutTextReachFlags kAxes = LayoutTextReachFlag_Horizontal | LayoutTextReachFlag_Vertical;
    if ((area.flags & kAxes) == 0) {
        to.flags |= area.flags;
        return;
    }
    bool empty = (to.flags & kAxes) == 0;
    to.laid = empty ? area.laid : layoutRectUnion(to.laid, area.laid);
    to.painted = empty ? area.painted : layoutRectUnion(to.painted, area.painted);
    to.flags |= area.flags;
}

// Returns the area of the box `node` of the list of `context` that paints from the containers `base`, as the walk
// visits it (LayoutWalk::paintEntry).
LayoutListArea listEntryArea(const LayoutTree* tree, LayoutListQuery query, LayoutNodeIndex node,
        const RawArray<LayoutContainerAt>& base, RawArray<LayoutContainerAt>& chain) {
    constexpr LayoutListArea kWarped{.flags = LayoutTextReachFlag_Warped};
    bool inlineBox = layoutIsInlineBox(tree, node);
    LayoutPlacement placement{};
    if (inlineBox) {
        placement = layoutCachePlacement(tree->cache, node);
        if (placement.parent == kPrLayoutNodeNone)
            return LayoutListArea{};
    }
    // A box that holds a list of its own paints the boxes of that list, which may be anywhere.
    if (layoutNodeLeadsWhole(tree, node) && layoutIsStackingContext(tree, node))
        return kWarped;
    // The box is where the context places it only if it paints in the containers of the list and in boxes inside them
    // that only clip.
    LayoutPositioned positioned = inlineBox ? layoutNodePositioned(tree, node) : layoutBoxPositioned(tree, node);
    chain.clear();
    layoutContainerChain(tree, LayoutContainerAt{positioned.container, positioned.containerPiece}, chain);
    if (chain.count < base.count)
        return kWarped;
    for (uint32_t i = 0; i < chain.count; ++i) {
        LayoutContainerAt at = chain.data[i];
        if (i < base.count) {
            if (!(at == base.data[i]))
                return kWarped;
            continue;
        }
        if (at.container == kLayoutContainerViewport || layoutContainerIsSticky(at.container))
            return kWarped;
        PrLayoutVec offset = kLayoutVecZero;
        const LayoutFragment* fragment = layoutCacheSplit(tree->cache, layoutContainerBox(at.container), at.piece, &offset);
        if (fragment == nullptr || layoutFragmentScrolls(tree, fragment))
            return kWarped;
    }
    if (!inlineBox) {
        const LayoutFragment* fragment = layoutCachePlaced(tree->cache, node);
        return fragment != nullptr ? listArea(tree, query, fragment, positioned.position) : LayoutListArea{};
    }
    // An inline box is visited in its pieces: each line that holds its parts and content, and each row around a block
    // inside it. The floats in its content are visited from where they are anchored.
    const LayoutFragment* container = layoutCachePlaced(tree->cache, placement.parent);
    if (container == nullptr)
        return LayoutListArea{};
    LayoutListArea area{};
    LayoutPieces pieces = layoutPiecesFrom(tree->cache, container, positioned.position, node, placement.at);
    LayoutPiece piece{};
    while (layoutPiecesNext(pieces, &piece)) {
        if (piece.kind == LayoutPieceKind_Group) {
            for (uint32_t i = piece.parts; i < piece.end; ++i) {
                if (piece.fragment->children[i].fragment->kind == LayoutFragmentKind_FloatAnchor)
                    return kWarped;
            }
        }
        listAreaOver(area, listArea(tree, query, piece.fragment, piece.offset));
    }
    return area;
}

// Frees what `index` holds.
void listIndexRelease(LayoutListIndex& index) {
    index.base.reset();
    index.areas.reset();
    index.nodes.reset();
}

// Returns where the queries hold the index of the boxes of the list `list` of `context` from `first` up to `end` for
// `query`, painted from the containers `base`, and finds it if they hold none that is current.
uint32_t listIndex(const LayoutTree* tree, LayoutListQuery query, LayoutNodeIndex context,
        const LayoutStackedBoxes& list, uint32_t first, uint32_t end, const RawArray<LayoutContainerAt>& base) {
    LayoutQueries& queries = tree->queries;
    if (queries.listLayouts != tree->layouts || queries.listEffects != tree->effects) {
        for (uint32_t i = 0; i < queries.lists.count; ++i)
            listIndexRelease(queries.lists.data[i]);
        queries.lists.clear();
        queries.listLayouts = tree->layouts;
        queries.listEffects = tree->effects;
    }
    auto sameBase = [&](const LayoutListIndex& index) {
        if (index.base.count != base.count)
            return false;
        for (uint32_t i = 0; i < base.count; ++i) {
            if (!(index.base.data[i] == base.data[i]))
                return false;
        }
        return true;
    };
    LayoutListIndex* index = nullptr;
    for (uint32_t i = 0; i < queries.lists.count && index == nullptr; ++i) {
        LayoutListIndex& at = queries.lists.data[i];
        if (at.context == context && at.first == first && at.query == query)
            index = &at;
    }
    if (index != nullptr && index->version == list.version && index->end == end && sameBase(*index))
        return uint32_t(index - queries.lists.data);
    PR_PERF_SCOPE("layout.list_index");
    if (index == nullptr)
        index = &queries.lists.emplace();
    else
        listIndexRelease(*index);
    *index = LayoutListIndex{.context = context, .first = first, .end = end, .query = query, .version = list.version};
    for (uint32_t i = 0; i < base.count; ++i)
        index->base.push(base.data[i]);
    uint32_t count = end - first;
    index->areas.resize(count);
    RawArray<LayoutContainerAt> chain;
    for (uint32_t i = 0; i < count; ++i)
        index->areas.data[i] = listEntryArea(tree, query, list.boxes[first + i].node, index->base, chain);
    chain.reset();
    uint32_t leaves = 1;
    while (leaves * kLayoutListLeaf < count)
        leaves *= 2;
    index->leaves = leaves;
    index->nodes.resize(2 * leaves);
    for (uint32_t i = 0; i < index->nodes.count; ++i)
        index->nodes.data[i] = LayoutListArea{};
    for (uint32_t i = 0; i < count; ++i)
        listAreaOver(index->nodes.data[leaves + i / kLayoutListLeaf], index->areas.data[i]);
    for (uint32_t i = leaves - 1; i >= 1; --i) {
        index->nodes.data[i] = index->nodes.data[2 * i];
        listAreaOver(index->nodes.data[i], index->nodes.data[2 * i + 1]);
    }
    return uint32_t(index - queries.lists.data);
}

// Returns the first box of `index` from `from` whose area `near` takes, or the index's end if there is none. An area
// that is Warped is taken by every query.
template <typename Near>
uint32_t listNext(const LayoutListIndex& index, uint32_t from, Near near) {
    auto takes = [&](const LayoutListArea& area) {
        return (area.flags & LayoutTextReachFlag_Warped) != 0 || near(area);
    };
    if (from >= index.end)
        return index.end;
    uint32_t k = from - index.first;
    uint32_t count = index.end - index.first;
    // Looks in the leaf that holds `k`, then climbs to the first subtree to its right that `near` takes, and descends
    // to its first leaf with a box that it takes.
    uint32_t node = index.leaves + k / kLayoutListLeaf;
    for (;;) {
        if (takes(index.nodes.data[node])) {
            if (node >= index.leaves) {
                uint32_t leaf = node - index.leaves;
                uint32_t stop = (leaf + 1) * kLayoutListLeaf < count ? (leaf + 1) * kLayoutListLeaf : count;
                for (uint32_t i = k > leaf * kLayoutListLeaf ? k : leaf * kLayoutListLeaf; i < stop; ++i) {
                    if (takes(index.areas.data[i]))
                        return index.first + i;
                }
            } else {
                node = 2 * node;
                continue;
            }
        }
        // Moves to the next subtree to the right: up while this is a right child, then to the sibling.
        while (node > 1 && (node & 1) != 0)
            node /= 2;
        if (node <= 1)
            return index.end;
        ++node;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Visitors

// Finds the nodes painted over a point, in painting order.
struct HitTester : LayoutWalkVisitor {
    const LayoutTree* tree;
    RawArray<PrLayoutVec> points;      // the point in each transform's space, the current last

    // True if the point is as painted, false if it is in layout coordinates, which no transform, scroll offset or
    // sticky offset moves, and where no scrollport clips.
    bool painted = true;

    // Whether each clip and transform, with those around it, excludes the point: a clip that does not hold it, or a
    // transform whose inverse does not reach it.
    RawArray<bool> outside;
    RawArray<uint32_t>* out;

    PrLayoutVec point() const { return points.data[points.count - 1]; }
    bool excluded() const { return outside.count != 0 && outside.data[outside.count - 1]; }

    // Enters only a subtree that can be hit at the point. A box that paints whole in it is hit from its stacking
    // context's list, in its own containers.
    bool enters(const LayoutFragment* fragment, PrLayoutVec offset) const {
        if (excluded())
            return false;
        LayoutHitArea area = placedHitArea(tree, fragment, offset);
        return layoutRectContains(painted ? area.painted : area.laid, point());
    }

    // Visits only the boxes of a long list that can be hit at the point.
    static constexpr bool kPicks = true;
    struct Picks {
        uint32_t index;
        PrLayoutVec point;          // in the viewport's content as laid out
    };
    bool picks(LayoutNodeIndex context, const LayoutStackedBoxes& list, uint32_t first, uint32_t end,
            const RawArray<LayoutContainerAt>& base, PrLayoutVec origin, PrLayoutVec reference, Picks& to) {
        if (end - first <= kPaintRun || excluded() || tree->stacking.fragmentationRoots.count != 0)
            return false;
        to = Picks{
            .index = listIndex(tree, LayoutListQuery_Hit, context, list, first, end, base),
            .point = point() - origin + reference,
        };
        return true;
    }
    uint32_t pick(const Picks& picks, uint32_t from) const {
        return listNext(tree->queries.lists.data[picks.index], from, [&](const LayoutListArea& area) {
            return (area.flags & LayoutTextReachFlag_Horizontal) != 0 &&
                layoutRectContains(painted ? area.painted : area.laid, picks.point);
        });
    }

    // Finds `fragment` at `rect` if hit testing can find it and nothing excludes the point (layoutHitFinds).
    void test(const LayoutFragment* fragment, PrLayoutRect rect, bool visible) {
        if (layoutHitFinds(tree, fragment, visible) && !excluded() && layoutRectContains(rect, point()))
            out->push(fragment->node);
    }

    // A box is hit only within the curves of its corners (css-backgrounds-3/#corner-clipping), which for a piece of a
    // box that a break slices are those of the unbroken box (layoutFragmentStitched), as it paints. As laid out, a
    // scroll container is also hit over its scrollable overflow, which some scroll offset brings into its scrollport.
    void box(const LayoutFragment* fragment, PrLayoutRect rect, bool visible, bool) {
        if (excluded())
            return;
        PrLayoutStyleIndex style = layoutTreeNode(tree, fragment->node).style;
        PrLayoutRect border = rect;
        uint8_t broken = layoutFragmentSliced(tree->styles, style, fragment);
        PrLayoutRect whole{};
        if (broken != 0 && layoutFragmentStitched(tree, fragment, rect, &whole)) {
            border = whole;
            broken = 0;
        }
        if (layoutBorderContains(tree->styles, style, border, broken, point()))
            test(fragment, rect, visible);
        else if (!painted && layoutFragmentScrolls(tree, fragment))
            test(fragment, layoutRectMoved(fragment->overflow, PrLayoutVec{rect.left, rect.top}), visible);
    }

    // An inline box's row is hit under the block it holds.
    void around(const LayoutFragment* fragment, PrLayoutRect rect, bool visible, LayoutPhase phase) {
        if (phase == LayoutPhase_Blocks)
            test(fragment, rect, visible);
    }

    void text(const LayoutFragment* fragment, PrLayoutVec offset, bool visible, uint32_t) {
        test(fragment, layoutRectAt(offset, fragment->extent), visible);
    }

    void pushClip(const LayoutFragment* fragment, PrLayoutRect rect) {
        bool inside = layoutRectContains(rect, point());
        PrCorner corners[PrRectCorner_Count];
        if (inside && layoutClipCorners(tree, fragment, rect, corners)) {
            PrCornerRect shape{.rect = prLayoutRectToPx(rect)};
            prMemCopy(shape.corners, corners, sizeof(corners));
            inside = prCornerRectContains(shape, PrVec2{prLayoutUnitToPx(point().x), prLayoutUnitToPx(point().y)});
        }
        outside.push(excluded() || !inside);
    }
    void popClip() { outside.pop(); }

    // The floats of a line-clamp container are not hit past its block-end content edge.
    void pushFloats(LayoutContainerAt, PrLayoutRect rect) {
        outside.push(excluded() || !layoutRectContains(rect, point()));
    }
    void popFloats() { outside.pop(); }

    // A clip path clips where a box is hit (css-masking-1/#clipping-paths).
    void pushClipPath(LayoutNodeIndex node, const LayoutWalkPlace& place) {
        PrLayoutVec at = point() - place.base;
        bool inside = excluded() || layoutEffectsContain(tree, node, place.container, place.at,
            PrVec2{prLayoutUnitToPx(at.x), prLayoutUnitToPx(at.y)});
        outside.push(excluded() || !inside);
    }
    void popClipPath() { outside.pop(); }

    void pushBoxClip(PrLayoutRect rect) { outside.push(excluded() || !layoutRectContains(rect, point())); }
    void popBoxClip() { outside.pop(); }

    PrLayoutVec pushScroll(const LayoutFragment* fragment, PrLayoutRect padding, PrLayoutVec scroll) {
        if (!painted) {
            pushBoxClip(layoutScrollClipLaid(tree, fragment, padding));
            return kLayoutVecZero;
        }
        pushClip(fragment, layoutScrollClip(tree, fragment, padding));
        return scroll;
    }
    void popScroll() { popClip(); }
    PrLayoutVec scrollViewport(PrLayoutVec scroll) { return painted ? scroll : kLayoutVecZero; }

    PrLayoutVec pushSticky(LayoutContainerAt at) {
        LayoutNodeIndex box = layoutContainerBox(at.container);
        return painted ? kLayoutVecZero - layoutNodeStickyShift(tree, box) : kLayoutVecZero;
    }

    // A point that the inverse of a transform does not reach, behind the eye or through a collapse, hits nothing in the
    // transform's space.
    void pushTransform(const PrDMatrix3& transform) {
        PrDAffine2 affine{};
        PrDAffine2 inverse{};
        PrDMatrix3 projective{};
        PrLayoutVec mapped = point();
        bool reached = false;
        if (!painted) {
            reached = true;
        } else if (prDAffine2FromDMatrix3(&transform, &affine)) {
            reached = prDAffine2Invert(affine, &inverse);
            if (reached)
                mapped = layoutVecMapped(inverse, point());
        } else {
            reached = prDMatrix3Invert(&transform, &projective) && layoutVecProjected(projective, point(), &mapped);
        }
        points.push(mapped);
        outside.push(excluded() || !reached);
    }
    void popTransform() {
        points.pop();
        outside.pop();
    }
};

bool textReads(const LayoutTree* tree, LayoutNodeIndex node, LayoutNodeIndex top, bool whole,
    const PrLayoutNodeFilter* PR_NULLABLE filter);

// Finds the position of text nearest a point (prLayoutTextPositionFromPoint): of the text that it reads, on the line
// nearest the point across lines, the position nearest it along the line. It enters only the subtrees whose text
// reaches near enough to be nearer than the nearest found so far, so it visits about the text around the point. As
// painted, the point maps into each transform's space as a hit test's does. In layout coordinates, nothing moves it.
struct NearestText : LayoutWalkVisitor {
    const LayoutTree* tree;
    LayoutNodeIndex top;            // the subtree whose text it reads
    bool whole;                     // `top` is the root of the walk, which holds only its text
    const PrLayoutNodeFilter* PR_NULLABLE filter;
    bool painted;
    bool inFlow;                    // reads only the text that no float or box out of flow inside `top` holds
    RawArray<PrDVec2> points;       // the point in each transform's space, the current last
    RawArray<bool> unreached;       // whether each transform, with those around it, does not reach the point
    PrLayoutRect lineBox;           // the line box of the text that the walk visits

    // The nearest text so far: how far the point is from its line across the line, and from its fragment along it.
    double nearestAcross = kPrF64Infinity;
    double nearestAlong = kPrF64Infinity;
    bool found = false;
    PrLayoutTextPosition position{};

    PrDVec2 point() const { return points.data[points.count - 1]; }
    bool excluded() const { return unreached.count != 0 && unreached.data[unreached.count - 1]; }

    // Returns true if text at `across` and `along` would be nearer than the nearest so far.
    bool nearer(double across, double along) const {
        return across < nearestAcross || (across == nearestAcross && along < nearestAlong);
    }

    // Returns true if `node` is related to the subtree whose text the search reads: in it, or around it, as a box that
    // holds the boxes of its text, such as their containing blocks.
    bool related(LayoutNodeIndex node) const {
        for (LayoutNodeIndex at = node; at != kPrLayoutNodeNone; at = layoutTreeNode(tree, at).parent) {
            if (at == top)
                return true;
        }
        for (LayoutNodeIndex at = top; at != kPrLayoutNodeNone; at = layoutTreeNode(tree, at).parent) {
            if (at == node)
                return true;
        }
        return false;
    }

    // Returns true if text in `area` could be nearer `p` than the nearest so far. The text is at least as far from the
    // point as the area is, across and along its lines.
    bool reachNear(const LayoutListArea& area, PrDVec2 p) const {
        LayoutTextReachFlags flags = area.flags;
        if ((flags & (LayoutTextReachFlag_Horizontal | LayoutTextReachFlag_Vertical)) == 0)
            return false;
        if (painted && (flags & LayoutTextReachFlag_Warped) != 0)
            return true;
        const PrLayoutRect& r = painted ? area.painted : area.laid;
        auto outside = [](double v, PrLayoutUnit lo, PrLayoutUnit hi) {
            double low = prLayoutUnitToPxDouble(lo);
            double high = prLayoutUnitToPxDouble(hi);
            return v < low ? low - v : v > high ? v - high : 0.0;
        };
        double x = outside(p.x, r.left, r.right);
        double y = outside(p.y, r.top, r.bottom);
        return ((flags & LayoutTextReachFlag_Horizontal) != 0 && nearer(y, x)) ||
            ((flags & LayoutTextReachFlag_Vertical) != 0 && nearer(x, y));
    }

    // Returns true if `node` is a float or a box out of flow inside `top`, whose text a search in flow leaves out.
    bool outOfFlow(LayoutNodeIndex node) const {
        if (node == top || layoutTreeNode(tree, node).kind == PrLayoutNodeKind_Text ||
                (!layoutIsOutOfFlow(tree, node) && !layoutIsFloat(tree, node)))
            return false;
        for (LayoutNodeIndex at = layoutTreeNode(tree, node).parent; at != kPrLayoutNodeNone;
                at = layoutTreeNode(tree, at).parent) {
            if (at == top)
                return true;
        }
        return whole;
    }

    // Returns true if a search in flow leaves out the text node `node`: if a float or a box out of flow inside `top`
    // holds it.
    bool leavesOut(LayoutNodeIndex node) const {
        if (!inFlow)
            return false;
        for (LayoutNodeIndex at = layoutTreeNode(tree, node).parent; at != kPrLayoutNodeNone && at != top;
                at = layoutTreeNode(tree, at).parent) {
            if (layoutIsOutOfFlow(tree, at) || layoutIsFloat(tree, at))
                return true;
        }
        return false;
    }

    bool enters(const LayoutFragment* fragment, PrLayoutVec offset) const {
        if (excluded() || (!whole && fragment->node != kPrLayoutNodeNone && !related(fragment->node)))
            return false;
        if (inFlow && fragment->kind == LayoutFragmentKind_Box && fragment->node != kPrLayoutNodeNone &&
                outOfFlow(fragment->node))
            return false;
        LayoutTextReach reach = placedTextReach(tree, fragment, offset);
        return reachNear(LayoutListArea{reach.laid, reach.painted, reach.flags}, point());
    }

    // Visits only the boxes of a long list whose text could be nearer the point than the nearest so far.
    static constexpr bool kPicks = true;
    struct Picks {
        uint32_t index;
        PrDVec2 point;              // in the viewport's content as laid out
    };
    bool picks(LayoutNodeIndex context, const LayoutStackedBoxes& list, uint32_t first, uint32_t end,
            const RawArray<LayoutContainerAt>& base, PrLayoutVec origin, PrLayoutVec reference, Picks& to) {
        if (end - first <= kPaintRun || excluded() || tree->stacking.fragmentationRoots.count != 0)
            return false;
        PrLayoutVec shift = reference - origin;
        PrDVec2 p = point();
        to = Picks{
            .index = listIndex(tree, LayoutListQuery_Text, context, list, first, end, base),
            .point = PrDVec2{p.x + prLayoutUnitToPxDouble(shift.x), p.y + prLayoutUnitToPxDouble(shift.y)},
        };
        return true;
    }
    uint32_t pick(const Picks& picks, uint32_t from) const {
        return listNext(tree->queries.lists.data[picks.index], from, [&](const LayoutListArea& area) {
            return reachNear(area, picks.point);
        });
    }

    void line(const LayoutFragment* fragment, PrLayoutVec at) { lineBox = layoutRectAt(at, fragment->extent); }

    void text(const LayoutFragment* fragment, PrLayoutVec at, bool, uint32_t) {
        if (excluded() || !textReads(tree, fragment->node, top, whole, filter) || leavesOut(fragment->node))
            return;
        PrDVec2 p = point();
        bool vertical = layoutStyleTraits(tree->styles, layoutFragmentStyle(tree, fragment)).vertical;
        PrLayoutRect box = layoutRectAt(at, fragment->extent);
        auto outside = [](double v, PrLayoutUnit lo, PrLayoutUnit hi) {
            double low = prLayoutUnitToPxDouble(lo);
            double high = prLayoutUnitToPxDouble(hi);
            return v < low ? low - v : v > high ? v - high : 0.0;
        };
        double across =
            vertical ? outside(p.x, lineBox.left, lineBox.right) : outside(p.y, lineBox.top, lineBox.bottom);
        double along = vertical ? outside(p.y, box.top, box.bottom) : outside(p.x, box.left, box.right);
        if (!nearer(across, along))
            return;
        nearestAcross = across;
        nearestAlong = along;
        double into;
        if (!vertical)
            into = p.x - prLayoutUnitToPxDouble(box.left);
        else if (fragment->turn == LayoutTextTurn_CounterClockwise)
            into = prLayoutUnitToPxDouble(box.bottom) - p.y;
        else
            into = p.y - prLayoutUnitToPxDouble(box.top);
        position = PrLayoutTextPosition{
            layoutNodeName(tree, fragment->node),
            layoutTextOffsetAt(tree, fragment, float(into)),
        };
        found = true;
    }

    PrLayoutVec pushScroll(const LayoutFragment*, PrLayoutRect, PrLayoutVec scroll) {
        return painted ? scroll : kLayoutVecZero;
    }
    PrLayoutVec scrollViewport(PrLayoutVec scroll) { return painted ? scroll : kLayoutVecZero; }
    PrLayoutVec pushSticky(LayoutContainerAt at) {
        LayoutNodeIndex box = layoutContainerBox(at.container);
        return painted ? kLayoutVecZero - layoutNodeStickyShift(tree, box) : kLayoutVecZero;
    }

    // A point that the inverse of a transform does not reach, behind the eye or through a collapse, is near no text in
    // the transform's space.
    void pushTransform(const PrDMatrix3& transform) {
        PrDVec2 mapped = point();
        bool reached = true;
        if (painted) {
            PrDMatrix3 inverse{};
            reached = prDMatrix3Invert(&transform, &inverse) && prDMatrix3MapPoint(&inverse, point(), &mapped);
        }
        points.push(mapped);
        unreached.push(excluded() || !reached);
    }
    void popTransform() {
        points.pop();
        unreached.pop();
    }
};

// Writes up to `capacity` of the nodes that a hit test found, in painting order, to `out`, topmost first and each once,
// and returns their number.
uint32_t topmostOnce(const LayoutTree* tree, const RawArray<uint32_t>& hits, PrLayoutNode* PR_NULLABLE out,
        uint32_t capacity) {
    uint32_t count = 0;
    for (uint32_t i = hits.count; i-- != 0;) {
        bool seen = false;
        for (uint32_t k = hits.count; k-- != i + 1 && !seen;)
            seen = hits.data[k] == hits.data[i];
        if (seen)
            continue;
        if (count < capacity)
            out[count] = layoutNodeName(tree, hits.data[i]);
        ++count;
    }
    return count;
}

// ---------------------------------------------------------------------------------------------------------------------
// Boxes

// Returns true if the node is in the tree's last layout: neither it nor any of its ancestors is absent from it
// (layoutIsAbsent), up to the root.
bool laidOut(const LayoutTree* tree, LayoutNodeIndex node) {
    if (node >= tree->nodes.count || !tree->nodes.data[node].live || tree->fragment == nullptr)
        return false;
    LayoutNodeIndex top = node;
    for (LayoutNodeIndex at = node; at != kPrLayoutNodeNone; at = layoutTreeNode(tree, at).parent) {
        if (layoutIsAbsent(tree, at))
            return false;
        top = at;
    }
    if (top != tree->root && !layoutTreeNode(tree, top).topLayer && !layoutTreeIsLaidOutRoot(tree, top))
        return false;
    // A node that a frame made since the last layout keeps the placement of the node that held its slot before, which
    // can name a box that is gone or is elsewhere. A placement holds only if each box that it passes through is an
    // ancestor of the box before it, as a containing block always is.
    for (LayoutNodeIndex at = node;;) {
        LayoutNodeIndex parent = layoutCachePlacement(tree->cache, at).parent;
        if (parent == kPrLayoutNodeNone)
            return true;
        LayoutNodeIndex above = layoutTreeNode(tree, at).parent;
        while (above != kPrLayoutNodeNone && above != parent)
            above = layoutTreeNode(tree, above).parent;
        if (above == kPrLayoutNodeNone)
            return false;
        at = parent;
    }
}

// The transform from a space to the coordinates that a query answers in, composed from the boxes that place it. The
// transform is affine until a box's transform with perspective joins it, and projective from then on.
struct Mapping {
    PrDAffine2 transform;
    PrDMatrix3 projective;          // used if `projected` is set
    bool projected;
    bool painted;                   // true for viewport coordinates, through transforms and scroll offsets
    bool sticky;                    // true if sticky boxes are at their sticky offsets

    // If set, the mapping is kept as stages instead of one composition: each projective transform is a stage of its
    // own, and the affine transforms between them compose into the stages around them. A point that maps back through
    // the stages one at a time is checked against each plane's eye, which one composed matrix cannot do.
    RawArray<PrDMatrix3>* PR_NULLABLE stages;
};

// Appends the composition that `m` holds to its stages, and starts a new one.
void flush(Mapping& m) {
    m.stages->push(m.projected ? m.projective : prDMatrix3FromDAffine2(m.transform));
    m.transform = prDAffine2Identity();
    m.projected = false;
}

// Appends `transform` to `m`.
void append(Mapping& m, const PrDMatrix3& transform) {
    PrDAffine2 affine{};
    if (!m.projected && prDAffine2FromDMatrix3(&transform, &affine)) {
        m.transform = prDAffine2Concat(m.transform, affine);
        return;
    }
    if (m.stages != nullptr) {
        flush(m);
        m.stages->push(transform);
        return;
    }
    if (!m.projected)
        m.projective = prDMatrix3FromDAffine2(m.transform);
    m.projective = prDMatrix3Concat(&m.projective, &transform);
    m.projected = true;
}

// Appends a move by `offset` to `m`.
void moveBy(Mapping& m, PrLayoutVec offset) {
    if (m.projected) {
        PrDMatrix3 move = prDMatrix3FromDAffine2(layoutTranslation(offset));
        m.projective = prDMatrix3Concat(&m.projective, &move);
    } else
        m.transform = prDAffine2Concat(m.transform, layoutTranslation(offset));
}

// Appends to `m` the mapping from the content of the box `node`, or from the viewport's content for kPrLayoutNodeNone,
// to the query's coordinates: its scroll offset if it is a scroll container, then the mapping from its border box.
void fromContent(const LayoutTree* tree, LayoutNodeIndex node, Mapping& m);

// Returns how far the sticky boxes that placements pass over move `node` from where its placement puts it: the node
// itself if it sticks, and the sticky inline boxes around it (layoutStickyInlineAround).
PrLayoutVec stickyMoves(const LayoutTree* tree, LayoutNodeIndex node) {
    PrLayoutVec moved = kLayoutVecZero;
    if (layoutTreeNode(tree, node).kind != PrLayoutNodeKind_Text && layoutNodeSticks(tree, node))
        moved = layoutNodeStickyShift(tree, node);
    for (LayoutNodeIndex at = layoutStickyInlineAround(tree, node); at != kPrLayoutNodeNone;
            at = layoutStickyInlineAround(tree, at))
        moved = moved + layoutNodeStickyShift(tree, at);
    return moved;
}

// Appends to `m` the mapping from the content of the block container of the inline box or text `node`, whose placement
// names it as `parent`, with the moves of the sticky boxes that its placement passes over.
void fromPieces(const LayoutTree* tree, LayoutNodeIndex node, LayoutNodeIndex parent, Mapping& m) {
    if (m.sticky)
        moveBy(m, stickyMoves(tree, node));
    fromContent(tree, parent, m);
}

// Appends to `m` the mapping from the border box of the fragment `fragment` of the box `node`, at `offset` from the
// border box of its first, to the query's coordinates: its transform, its position in its parent's content with the
// moves of the sticky boxes that its placement passes over, and onward from there. The root and the absolutely
// positioned boxes that the viewport holds are in the viewport's scrolled content, and the fixed boxes that it holds
// are in the viewport itself.
void fromPiece(const LayoutTree* tree, LayoutNodeIndex node, const LayoutFragment* PR_NULLABLE fragment,
        PrLayoutVec offset, Mapping& m) {
    if (m.painted && fragment != nullptr && layoutFragmentPaintsWhole(tree, fragment)) {
        PrLayoutStyleIndex style = layoutTreeNode(tree, node).style;
        if (layoutStyleTraits(tree->styles, style).transforms)
            append(m, layoutBoxPlane(tree, fragment, kLayoutVecZero, nullptr));
    }
    LayoutPlacement placement = layoutCachePlacement(tree->cache, node);
    moveBy(m, placement.offset + offset);
    if (m.sticky)
        moveBy(m, stickyMoves(tree, node));
    if (placement.parent != kPrLayoutNodeNone) {
        fromContent(tree, placement.parent, m);
        return;
    }
    // The viewport scrolls the content of its root and of the boxes of its top layer that are not fixed, and no other
    // root's (layoutRootScrolls).
    bool root = layoutTreeNode(tree, node).parent == kPrLayoutNodeNone;
    if (m.painted && layoutRootScrolls(tree, layoutNodeRoot(tree, node)) && (root || !layoutIsFixed(tree, node)))
        moveBy(m, kLayoutVecZero - layoutViewportScroll(tree, tree->fragment));
}

// Appends to `m` the mapping from the border box of the box `node`, of its first fragment, to the query's coordinates
// (fromPiece).
void fromBox(const LayoutTree* tree, LayoutNodeIndex node, Mapping& m) {
    fromPiece(tree, node, layoutCachePlaced(tree->cache, node), kLayoutVecZero, m);
}

void fromContent(const LayoutTree* tree, LayoutNodeIndex node, Mapping& m) {
    const LayoutFragment* fragment = layoutCachePlaced(tree->cache, node);
    if (m.painted && layoutFragmentScrolls(tree, fragment))
        moveBy(m, kLayoutVecZero - layoutFragmentScroll(tree, fragment));
    fromBox(tree, node, m);
}

// Returns `rect` mapped by `m`.
PrLayoutRect mapped(const Mapping& m, PrLayoutRect rect) {
    return m.projected ? layoutRectProjected(m.projective, rect) : layoutRectMapped(m.transform, rect);
}

// A text fragment of a text node, at `offset` in its block container's content, and the line box that holds it.
struct PlacedText {
    const LayoutFragment* fragment;
    PrLayoutVec offset;
    PrLayoutRect line;
    const LayoutFragment* lineFragment;
};

// Calls `fn` with each text fragment of the text `node`, in content order and in its block container's content. Its
// first fragment is on the line that `lines` starts at. The text is on consecutive lines from there, across the columns
// and pieces of the container (LayoutLines), up to the first line without it or a block inside an inline box.
template <typename Fn>
void eachText(LayoutNodeIndex node, LayoutLines lines, Fn fn) {
    // A text that the last layout gave no fragment keeps a placement from an older layout, which may name a line that
    // no longer exists.
    if (lines.at.child >= lines.container->childCount)
        return;
    LayoutLineAt next{};
    while (layoutLinesNext(lines, &next)) {
        const LayoutFragment* line = next.fragment;
        if (line->kind == LayoutFragmentKind_Around)
            return;
        if (line->kind != LayoutFragmentKind_Line)
            continue;
        PrLayoutRect lineRect = layoutRectAt(next.offset, line->extent);
        bool found = false;
        for (uint32_t k = 0; k < line->childCount; ++k) {
            const LayoutChild& child = line->children[k];
            if (child.fragment->kind == LayoutFragmentKind_Text && child.fragment->node == node) {
                fn(PlacedText{child.fragment, next.offset + child.offset, lineRect, line});
                found = true;
            }
        }
        if (!found)
            return;
    }
}

// Appends the line rectangles of the text `node`, in content order and in its block container's content (eachText). A
// break has no extent along its line, and only gives a caret a place. An ellipsis is not part of the text, so it adds
// no rectangle.
void textBoxes(LayoutNodeIndex node, const LayoutLines& lines, RawArray<PrLayoutRect>& out) {
    eachText(node, lines, [&](const PlacedText& piece) {
        if ((piece.fragment->flags & (LayoutFragmentFlag_Break | LayoutFragmentFlag_Ellipsing)) == 0)
            out.push(layoutRectAt(piece.offset, piece.fragment->extent));
    });
}

// Appends the boxes of the inline box `node`, which opens on the line `at` of its block container `container`, in
// content order and in its container's content: its parts on lines, and its rows around the blocks inside it.
void inlineBoxes(const LayoutTree* tree, LayoutNodeIndex node, const LayoutFragment* container, LayoutPieceAt at,
        RawArray<PrLayoutRect>& out) {
    LayoutPieces pieces = layoutPiecesFrom(tree->cache, container, kLayoutVecZero, node, at);
    LayoutPiece piece{};
    while (layoutPiecesNext(pieces, &piece)) {
        if (piece.kind == LayoutPieceKind_Row) {
            out.push(layoutRectAt(piece.offset, piece.fragment->extent));
            continue;
        }
        for (uint32_t k = piece.first; k < piece.parts; ++k) {
            const LayoutChild& part = piece.fragment->children[k];
            out.push(layoutRectAt(piece.offset + part.offset, part.fragment->extent));
        }
    }
}

// Appends the boxes of `node` in the last layout to `out`, in content order and unmapped, and appends to `m` the
// mapping from the space they are in to the query's coordinates. A box element's box is its border box at the origin of
// its own space. The pieces of an inline box or a text are in the content of their block container. The node must be in
// the last layout (laidOut).
void laidOutBoxesIn(const LayoutTree* tree, LayoutNodeIndex node, Mapping& m, RawArray<PrLayoutRect>& out) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (n.kind == PrLayoutNodeKind_LineBreak)
        return;
    bool pieces = n.kind == PrLayoutNodeKind_Text || layoutIsInlineBox(tree, node);
    if (!pieces) {
        const LayoutFragment* fragment = layoutCachePlaced(tree->cache, node);
        if (fragment == nullptr)
            return;
        fromBox(tree, node, m);
        out.push(layoutRectAt(kLayoutVecZero, fragment->extent));
        return;
    }
    LayoutPlacement placement = layoutCachePlacement(tree->cache, node);
    if (placement.parent == kPrLayoutNodeNone)
        return;
    const LayoutFragment* container = layoutCachePlaced(tree->cache, placement.parent);
    fromPieces(tree, node, placement.parent, m);
    if (n.kind == PrLayoutNodeKind_Text)
        textBoxes(node, layoutLinesFrom(tree->cache, container, kLayoutVecZero, placement.at), out);
    else
        inlineBoxes(tree, node, container, placement.at, out);
}

// Appends the boxes of `node`, as laidOutBoxesIn does, if the node is in the last layout.
void boxesIn(const LayoutTree* tree, LayoutNodeIndex node, Mapping& m, RawArray<PrLayoutRect>& out) {
    if (laidOut(tree, node))
        laidOutBoxesIn(tree, node, m, out);
}

// Appends the boxes of `node` in the last layout to `out`, in `coordinates` and in content order: where the last layout
// placed the node, mapped through the boxes that place it. A box that a fragmentation break crossed has a box for each
// of its pieces (layoutCacheSplits), each mapped through its own transform.
void boxesOf(const LayoutTree* tree, PrLayoutCoordinates coordinates, LayoutNodeIndex node, RawArray<PrLayoutRect>& out) {
    Mapping m{
        .transform = prDAffine2Identity(),
        .painted = coordinates == PrLayoutCoordinates_Viewport,
        .sticky = coordinates != PrLayoutCoordinates_Layout,
    };
    if (!laidOut(tree, node))
        return;
    Span<const LayoutSplit> splits = layoutCacheSplits(tree->cache, node);
    const LayoutFragment* fragment = layoutCachePlaced(tree->cache, node);
    if (splits.count() != 0 && fragment != nullptr) {
        Mapping firstMapping = m;
        fromPiece(tree, node, fragment, kLayoutVecZero, firstMapping);
        out.push(mapped(firstMapping, layoutRectAt(kLayoutVecZero, fragment->extent)));
        for (uint32_t i = 0; i < splits.count(); ++i) {
            Mapping piece = m;
            fromPiece(tree, node, splits[i].fragment, splits[i].offset, piece);
            out.push(mapped(piece, layoutRectAt(kLayoutVecZero, splits[i].fragment->extent)));
        }
        return;
    }
    uint32_t first = out.count;
    laidOutBoxesIn(tree, node, m, out);
    for (uint32_t i = first; i < out.count; ++i)
        out.data[i] = mapped(m, out.data[i]);
}

// Calls `fn` with each text fragment of the text `node` in the last layout, in content order and in its block
// container's content, and appends to `m` the mapping from that content to the query's coordinates. Returns false if
// the node is not text that the last layout placed.
template <typename Fn>
bool textPieces(const LayoutTree* tree, LayoutNodeIndex node, Mapping& m, Fn fn) {
    if (!laidOut(tree, node) || layoutTreeNode(tree, node).kind != PrLayoutNodeKind_Text)
        return false;
    LayoutPlacement placement = layoutCachePlacement(tree->cache, node);
    if (placement.parent == kPrLayoutNodeNone)
        return false;
    fromPieces(tree, node, placement.parent, m);
    eachText(node, layoutLinesFrom(tree->cache, layoutCachePlaced(tree->cache, placement.parent), kLayoutVecZero,
        placement.at), fn);
    return true;
}

// Returns how far `offset` is from the bytes of the text fragment, in bytes, doubled, plus one if the fragment holds
// the offset only at the end that `affinity` does not prefer. The least is the fragment that a caret at the offset
// stands in.
uint32_t caretDistance(const LayoutFragment* fragment, uint32_t offset, PrTextAffinity affinity) {
    uint32_t start = layoutTextStart(fragment);
    uint32_t end = fragment->text.end;
    if (offset < start)
        return 2 * (start - offset);
    if (offset > end)
        return 2 * (offset - end);
    bool preferred = affinity == PrTextAffinity_Downstream ? offset < end : offset > start;
    return preferred ? 0 : 1;
}

// Returns the fragment of the box of the element `node` from the last layout, or null if `node` is an inline box, text,
// an element that generates no box, or an erased node. Every box of an element except an inline box has a fragment of
// its own, placed with it. A placement outlives its box if the index, or an ancestor, no longer generates one.
const LayoutFragment* PR_NULLABLE placedBoxOf(const PrLayoutTree* tree, PrLayoutNode node) {
    const LayoutTree* t = tree;
    if (!prLayoutNodeIsValid(tree, node) || t->fragment == nullptr)
        return nullptr;
    LayoutNodeIndex index = uint32_t(node);
    const LayoutTreeNode& n = layoutTreeNode(t, index);
    bool inlineBox = layoutKindIsElement(n.kind) &&
        prLayoutDisplayIsInlineBox(layoutBoxStyle(t->styles, n.style).display);
    if (n.kind == PrLayoutNodeKind_Text || n.kind == PrLayoutNodeKind_LineBreak || inlineBox)
        return nullptr;
    uint32_t top = index;
    for (uint32_t at = index; at != kPrLayoutNodeNone; at = layoutTreeNode(t, at).parent) {
        if (layoutIsAbsent(t, at))
            return nullptr;
        top = at;
    }
    if (top != t->root && !layoutTreeNode(t, top).topLayer && !layoutTreeIsLaidOutRoot(t, top))
        return nullptr;
    return layoutCachePlaced(t->cache, index);
}

// Fills the index of each text node's item from the shapings of the tree's contexts.
void indexRenderedItems(LayoutTree* tree) {
    LayoutQueries& queries = tree->queries;
    queries.rendered.clear();
    queries.renderedLayouts = tree->layouts;
    for (uint32_t i = 0; i < tree->shapings.count; ++i) {
        const LayoutInlineShaping* shaping = tree->shapings.data[i];
        if (shaping == nullptr)
            continue;
        for (uint32_t k = 0; k < shaping->items.count; ++k) {
            const LayoutInlineItem& item = shaping->items.data[k];
            if (item.kind != LayoutInlineItemKind_Text)
                continue;
            while (queries.rendered.count <= item.node)
                queries.rendered.push(LayoutRenderedItem{});
            queries.rendered.data[item.node] = LayoutRenderedItem{shaping, k};
        }
    }
}

// Returns true if nothing that a line holds comes before byte `byte` of item `at` on its line: the segment starts
// there, or a forced break comes before it.
bool startsLine(const LayoutInlineShaping& shaping, uint32_t at, uint32_t byte) {
    if (byte > shaping.items.data[at].start)
        return shaping.text.data[byte - 1] == '\n';
    for (uint32_t i = at; i-- != 0;) {
        const LayoutInlineItem& item = shaping.items.data[i];
        switch (item.kind) {
            case LayoutInlineItemKind_Text:
                if (item.end > item.start)
                    return shaping.text.data[item.end - 1] == '\n';
                break;
            case LayoutInlineItemKind_Atomic: return false;
            case LayoutInlineItemKind_Break:
            case LayoutInlineItemKind_Block: return true;
            default: break;
        }
    }
    return true;
}

// Returns true if nothing that a line holds comes at byte `byte` or after it, past item `at`: the segment ends there,
// or a forced break comes next.
bool endsLine(const LayoutInlineShaping& shaping, uint32_t at, uint32_t byte) {
    if (byte < shaping.items.data[at].end)
        return shaping.text.data[byte] == '\n';
    for (uint32_t i = at + 1; i < shaping.items.count; ++i) {
        const LayoutInlineItem& item = shaping.items.data[i];
        switch (item.kind) {
            case LayoutInlineItemKind_Text:
                if (item.end > item.start)
                    return shaping.text.data[item.start] == '\n';
                break;
            case LayoutInlineItemKind_Atomic: return false;
            case LayoutInlineItemKind_Break:
            case LayoutInlineItemKind_Block: return true;
            default: break;
        }
    }
    return true;
}

// What the rendered text steps have produced. A run of required line breaks waits until text follows it, so that none
// stands at the start or the end of the result.
struct RenderedWalk {
    LayoutTree* tree;
    PrLayoutNodeFilter filter;
    PrTextBuffer out;
    uint32_t breaks;

    // The range of a query of part of the text: the walk takes nothing before `start` and stops at `end`. A walk of all
    // of the text is in its range throughout.
    bool ranged;
    PrLayoutTextPosition start;
    PrLayoutTextPosition end;
    bool inside;
    bool done;
};

void renderedAppend(RenderedWalk& walk, PrStringView text) {
    if (text.size == 0 || !walk.inside)
        return;
    if (prTextBufferView(&walk.out).size != 0) {
        for (uint32_t i = 0; i < walk.breaks; ++i)
            prTextBufferAppendChar(&walk.out, '\n');
    }
    walk.breaks = 0;
    prTextBufferAppend(&walk.out, text);
}

void renderedRequireBreaks(RenderedWalk& walk, uint32_t breaks) {
    walk.breaks = breaks > walk.breaks ? breaks : walk.breaks;
}

void renderedAppendTextNode(RenderedWalk& walk, LayoutNodeIndex node) {
    const LayoutQueries& queries = walk.tree->queries;
    // The source offsets of the node's text that the range keeps, from `from` up to `to`.
    uint32_t from = 0;
    uint32_t to = UINT32_MAX;
    if (walk.ranged) {
        PrLayoutNode name = layoutNodeName(walk.tree, node);
        if (name == walk.start.node) {
            walk.inside = true;
            from = walk.start.offset;
        }
        if (name == walk.end.node) {
            walk.done = true;
            to = walk.end.offset;
        }
        if (!walk.inside)
            return;
    }
    if (node >= queries.rendered.count || queries.rendered.data[node].shaping == nullptr)
        return;
    const LayoutRenderedItem& found = queries.rendered.data[node];
    const LayoutInlineShaping& shaping = *found.shaping;
    const LayoutInlineItem& item = shaping.items.data[found.item];
    uint32_t start = item.start;
    uint32_t end = item.end;
    if (start < end && (shaping.spaces.data[start] & PrTextSpaceFlag_Collapsible) != 0 &&
            startsLine(shaping, found.item, start))
        ++start;
    if (start < end && (shaping.spaces.data[end - 1] & PrTextSpaceFlag_Collapsible) != 0 &&
            endsLine(shaping, found.item, end))
        --end;
    // Each byte stands for the character of the node's text that it was collected from.
    while (start < end && shaping.sources.data[start] < from)
        ++start;
    while (start < end && shaping.sources.data[end - 1] >= to)
        --end;
    renderedAppend(walk, PrStringView{shaping.text.data + start, end - start});
}

PrLayoutDisplay renderedDisplay(const LayoutTree* tree, LayoutNodeIndex node) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    return layoutKindIsElement(n.kind) ? layoutBoxStyle(tree->styles, n.style).display : PrLayoutDisplay_Inline;
}

bool isTableRowGroup(PrLayoutDisplay display) {
    return display == PrLayoutDisplay_TableRowGroup || display == PrLayoutDisplay_TableHeaderGroup ||
        display == PrLayoutDisplay_TableFooterGroup;
}

// Returns true if a sibling after `node` has the display `display`.
bool hasLaterSibling(const LayoutTree* tree, LayoutNodeIndex node, PrLayoutDisplay display) {
    for (LayoutNodeIndex at = layoutTreeNode(tree, node).next; at != kPrLayoutNodeNone; at =
            layoutTreeNode(tree, at).next) {
        if (renderedDisplay(tree, at) == display)
            return true;
    }
    return false;
}

// Returns true if a row follows `row` in its table, in its row group or in a later one.
bool hasLaterRow(const LayoutTree* tree, LayoutNodeIndex row) {
    if (hasLaterSibling(tree, row, PrLayoutDisplay_TableRow))
        return true;
    LayoutNodeIndex group = layoutTreeNode(tree, row).parent;
    if (group == kPrLayoutNodeNone || !isTableRowGroup(renderedDisplay(tree, group)))
        return false;
    for (LayoutNodeIndex at = layoutTreeNode(tree, group).next; at != kPrLayoutNodeNone;
            at = layoutTreeNode(tree, at).next) {
        PrLayoutDisplay display = renderedDisplay(tree, at);
        if (display == PrLayoutDisplay_TableRow)
            return true;
        if (isTableRowGroup(display) && layoutTreeNode(tree, at).first != kPrLayoutNodeNone)
            return true;
    }
    return false;
}

// Returns true if the box of an element is block-level or a table caption, or is out of flow, which blockifies it.
bool rendersAsBlock(const LayoutTree* tree, LayoutNodeIndex node) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    const PrLayoutBoxStyle& box = layoutBoxStyle(tree->styles, n.style);
    if (n.positioned || box.floating != PrLayoutFloat_None || box.display == PrLayoutDisplay_TableCaption)
        return true;
    return !prLayoutDisplayIsInlineLevel(box.display) && !prLayoutDisplayIsLayoutInternal(box.display);
}

void renderedCollectChildren(RenderedWalk& walk, LayoutNodeIndex node);

// html/#rendered-text-collection-steps, for a node that the tree holds. A node without a box in the tree, as display:
// none gives, is not rendered, and display: contents gives its children to its parent.
void renderedCollect(RenderedWalk& walk, LayoutNodeIndex node) {
    LayoutTree* tree = walk.tree;
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (walk.done)
        return;
    PrLayoutNode name = layoutNodeName(tree, node);
    bool skipped = (n.rendered & PrLayoutRenderedFlag_Skipped) != 0 ||
        (walk.filter.skips != nullptr && walk.filter.skips(walk.filter.context, name));
    // A text node that a range starts or ends in bounds the range whether or not its text is read.
    if (skipped && walk.ranged && n.kind == PrLayoutNodeKind_Text) {
        walk.inside = walk.inside || name == walk.start.node;
        walk.done = name == walk.end.node;
    }
    if (skipped)
        return;
    LayoutNodeIndex parent = n.parent;
    bool visible = parent == kPrLayoutNodeNone ||
        layoutColorStyle(tree->styles, layoutTreeNode(tree, parent).style).visibility == PrLayoutVisibility_Visible;
    switch (n.kind) {
        case PrLayoutNodeKind_Text:
            if (visible) {
                renderedAppendTextNode(walk, node);
            } else if (walk.ranged) {
                walk.inside = walk.inside || name == walk.start.node;
                walk.done = name == walk.end.node;
            }
            return;
        case PrLayoutNodeKind_LineBreak:
            if (visible)
                renderedAppend(walk, "\n");
            return;
        case PrLayoutNodeKind_Replaced: {
            uint32_t breaks = rendersAsBlock(tree, node) ? 1 : 0;
            renderedRequireBreaks(walk, breaks);
            const LayoutReplaced& replaced = layoutReplaced(tree, node);
            if (replaced.text != nullptr) {
                PrRawString text = replaced.text(replaced.textContext);
                renderedAppend(walk, prRawStringView(&text));
                prRawStringReset(&text);
            }
            renderedRequireBreaks(walk, breaks);
            return;
        }
        default:
            break;
    }
    PrLayoutDisplay display = layoutBoxStyle(tree->styles, n.style).display;
    if (display == PrLayoutDisplay_None || display == PrLayoutDisplay_Marker)
        return;
    if (layoutColorStyle(tree->styles, n.style).visibility != PrLayoutVisibility_Visible) {
        renderedCollectChildren(walk, node);
        return;
    }
    uint32_t breaks = 0;
    if ((n.rendered & PrLayoutRenderedFlag_Paragraph) != 0)
        breaks = 2;
    else if ((n.rendered & PrLayoutRenderedFlag_Inline) == 0 && rendersAsBlock(tree, node))
        breaks = 1;
    renderedRequireBreaks(walk, breaks);
    renderedCollectChildren(walk, node);
    if (display == PrLayoutDisplay_TableCell && hasLaterSibling(tree, node, PrLayoutDisplay_TableCell))
        renderedAppend(walk, "\t");
    else if (display == PrLayoutDisplay_TableRow && hasLaterRow(tree, node))
        renderedAppend(walk, "\n");
    renderedRequireBreaks(walk, breaks);
}

void renderedCollectChildren(RenderedWalk& walk, LayoutNodeIndex node) {
    if ((layoutTreeNode(walk.tree, node).rendered & PrLayoutRenderedFlag_ChildrenSkipped) != 0)
        return;
    for (LayoutNodeIndex child = layoutTreeNode(walk.tree, node).first; child != kPrLayoutNodeNone && !walk.done;
            child = layoutTreeNode(walk.tree, child).next)
        renderedCollect(walk, child);
}

bool caretPx(PrLayoutTree* tree, PrLayoutNode text, uint32_t offset, PrTextAffinity affinity, PrRect* out) {
    PrLayoutRect rect{};
    if (!prLayoutNodeTextCaret(tree, text, offset, affinity, PrLayoutCoordinates_Viewport, &rect))
        return false;
    *out = prLayoutRectToPx(rect);
    return true;
}

// Returns true if `node` is a text node that `filter` skips.
bool skipsText(const LayoutTree* tree, LayoutNodeIndex node, const PrLayoutNodeFilter* PR_NULLABLE filter) {
    return filter != nullptr && filter->skips != nullptr && layoutTreeNode(tree, node).kind == PrLayoutNodeKind_Text &&
        filter->skips(filter->context, layoutNodeName(tree, node));
}

// Returns true if a query of the text of the subtree of `top` reads the text `node`: if it is in the subtree, or
// `whole` says that every node it meets is, and `filter` does not skip it.
bool textReads(const LayoutTree* tree, LayoutNodeIndex node, LayoutNodeIndex top, bool whole,
        const PrLayoutNodeFilter* PR_NULLABLE filter) {
    if (node == kPrLayoutNodeNone || layoutTreeNode(tree, node).kind != PrLayoutNodeKind_Text || skipsText(tree, node, filter))
        return false;
    if (whole)
        return true;
    for (LayoutNodeIndex at = node; at != kPrLayoutNodeNone; at = layoutTreeNode(tree, at).parent) {
        if (at == top)
            return true;
    }
    return false;
}

// Returns the node after `at` in the preorder of the subtree of `top`, or kPrLayoutNodeNone at its end.
LayoutNodeIndex subtreeNext(const LayoutTree* tree, LayoutNodeIndex at, LayoutNodeIndex top) {
    const LayoutTreeNode& n = layoutTreeNode(tree, at);
    if (n.first != kPrLayoutNodeNone)
        return n.first;
    while (at != top && layoutTreeNode(tree, at).next == kPrLayoutNodeNone)
        at = layoutTreeNode(tree, at).parent;
    return at == top ? LayoutNodeIndex(kPrLayoutNodeNone) : layoutTreeNode(tree, at).next;
}

// Returns the node before `at` in the preorder of the subtree of `top`, or kPrLayoutNodeNone at its start.
LayoutNodeIndex subtreePrevious(const LayoutTree* tree, LayoutNodeIndex at, LayoutNodeIndex top) {
    if (at == top)
        return kPrLayoutNodeNone;
    LayoutNodeIndex before = layoutTreeNode(tree, at).previous;
    if (before == kPrLayoutNodeNone)
        return layoutTreeNode(tree, at).parent;
    while (layoutTreeNode(tree, before).last != kPrLayoutNodeNone)
        before = layoutTreeNode(tree, before).last;
    return before;
}

// A text fragment on a line of a query of lines, and where its line-left edge stands along the line.
struct LinePiece {
    const LayoutFragment* fragment;
    LayoutNodeIndex node;
    float along;
};

// A line box of a query of lines: its fragment, where it stands in its block container's content, its box in layout
// coordinates, and the container. A fragment can be placed more than once, and each place is a line of its own.
struct LineKey {
    const LayoutFragment* fragment;
    PrLayoutVec at;
    PrLayoutRect rect;
    LayoutNodeIndex container;
};

bool sameLine(const LineKey& a, const LineKey& b) {
    return a.fragment == b.fragment && a.container == b.container && a.rect.left == b.rect.left &&
        a.rect.top == b.rect.top;
}

// The text that a query of lines reads: the text nodes of the subtree of `top` that the last layout placed and that
// `filter` does not skip. The query's lines are those that hold any of that text, in the order in which a walk of the
// subtree in preorder first meets them. A query reads only the lines near the one it starts from.
struct LineQuery {
    const LayoutTree* tree;
    LayoutNodeIndex top;
    const PrLayoutNodeFilter* PR_NULLABLE filter;
    bool whole;                     // `top` is a root, so every node on a line of its text is in its subtree
};

// Returns true if the query reads the text of `node`.
bool reads(const LineQuery& q, LayoutNodeIndex node) {
    return textReads(q.tree, node, q.top, q.whole, q.filter) && laidOut(q.tree, node) &&
        layoutCachePlacement(q.tree->cache, node).parent != kPrLayoutNodeNone;
}

// Calls `fn` with each text fragment of the text `node` and the line that holds it, in content order.
template <typename Fn>
void eachLinePiece(const LineQuery& q, LayoutNodeIndex node, Fn fn) {
    Mapping m{.transform = prDAffine2Identity()};
    LayoutNodeIndex container = layoutCachePlacement(q.tree->cache, node).parent;
    textPieces(q.tree, node, m, [&](const PlacedText& piece) {
        PrLayoutVec at{piece.line.left, piece.line.top};
        fn(piece, LineKey{piece.lineFragment, at, mapped(m, piece.line), container});
    });
}

// Returns the first node in content order whose text the query reads on `line`, where a walk of the query's text first
// meets the line, or kPrLayoutNodeNone if the line holds none of it. A line's children are in tree order.
LayoutNodeIndex firstNodeOn(const LineQuery& q, const LineKey& line) {
    for (uint32_t k = 0; k < line.fragment->childCount; ++k) {
        const LayoutFragment* child = line.fragment->children[k].fragment;
        if (child->kind == LayoutFragmentKind_Text && reads(q, child->node) &&
                layoutCachePlacement(q.tree->cache, child->node).parent == line.container)
            return child->node;
    }
    return kPrLayoutNodeNone;
}

// Finds the line after `line` among the query's lines. The walk starts at the node where the query first meets the
// line, and stops at the first line that it meets for the first time, so it passes over no more than the text of the
// lines between, such as an inline-block's on the line.
bool nextLine(const LineQuery& q, const LineKey& line, LineKey* out) {
    LayoutNodeIndex first = firstNodeOn(q, line);
    bool past = false;
    bool found = false;
    for (LayoutNodeIndex at = first; at != kPrLayoutNodeNone && !found; at = subtreeNext(q.tree, at, q.top)) {
        if (!reads(q, at))
            continue;
        eachLinePiece(q, at, [&](const PlacedText&, const LineKey& key) {
            if (found)
                return;
            if (sameLine(key, line)) {
                past = true;
                return;
            }
            if (past && firstNodeOn(q, key) == at) {
                *out = key;
                found = true;
            }
        });
    }
    return found;
}

// Finds the line before `line` among the query's lines: walking back from the node where the query first meets the
// line, the last line met at the node where the query first meets that line.
bool previousLine(const LineQuery& q, const LineKey& line, LineKey* out) {
    LayoutNodeIndex first = firstNodeOn(q, line);
    RawArray<LineKey> keys;
    bool found = false;
    for (LayoutNodeIndex at = first; at != kPrLayoutNodeNone && !found; at = subtreePrevious(q.tree, at, q.top)) {
        if (!reads(q, at))
            continue;
        keys.clear();
        uint32_t end = UINT32_MAX;
        eachLinePiece(q, at, [&](const PlacedText&, const LineKey& key) {
            if (at == first && end == UINT32_MAX && sameLine(key, line))
                end = keys.count;
            keys.push(key);
        });
        for (uint32_t i = end < keys.count ? end : keys.count; i-- != 0 && !found;) {
            if (!sameLine(keys.data[i], line) && firstNodeOn(q, keys.data[i]) == at) {
                *out = keys.data[i];
                found = true;
            }
        }
    }
    keys.reset();
    return found;
}

// Returns where the line-left edge of `rect`, the box of a fragment in layout coordinates, stands along its line, with
// `along` growing in the line-right direction.
float lineLeftAlong(const LayoutTree* tree, const LayoutFragment* fragment, const PrLayoutRect& rect) {
    if (!layoutStyleTraits(tree->styles, layoutFragmentStyle(tree, fragment)).vertical)
        return prLayoutUnitToPx(rect.left);
    if (fragment->turn == LayoutTextTurn_CounterClockwise)
        return -prLayoutUnitToPx(rect.bottom);
    return prLayoutUnitToPx(rect.top);
}

// Returns true if the fragment has a stop at the boundary `at`: a cluster inside a run of collapsed white space is not
// a place of its own, since a caret's move there would not show.
bool isLineStop(const LayoutFragment* fragment, PrStringView text, uint32_t at) {
    if (at >= fragment->text.end || at >= text.size)
        return true;
    char c = text.data[at];
    if (c != ' ' && c != '\t' && c != '\n')
        return true;
    const LayoutCaretStop* stops = layoutFragmentTextStops(fragment);
    for (uint32_t i = 0; i < fragment->text.stopCount; ++i) {
        if (stops[i].byte == at)
            return true;
    }
    return false;
}

// How near two stops stand, in px, to be one place: fragments are each placed in layout units.
constexpr float kLineStopSamePlace = 0.05f;

// Appends the stops of the fragment of `piece`, in order of `along`. A stop at a position that the last stop has, at
// the same place, is one stop, which stands with the text after it.
void appendLineStops(const PrLayoutTree* tree, const LinePiece& piece, RawArray<PrLayoutLineStop>& out) {
    const LayoutFragment* fragment = piece.fragment;
    PrLayoutNode name = layoutNodeName(tree, piece.node);
    PrStringView all = prLayoutNodeText(tree, name);
    uint32_t start = layoutTextStart(fragment);
    uint32_t end = fragment->text.end < all.size ? fragment->text.end : uint32_t(all.size);
    bool lone = (fragment->flags & LayoutFragmentFlag_Break) != 0;
    uint32_t first = out.count;
    PrStringView view{all.data, end};
    for (uint32_t b = start;;) {
        if (lone || isLineStop(fragment, all, b)) {
            PrTextAffinity affinity = PrTextAffinity_Downstream;
            if (!lone && b == end && b > start)
                affinity = PrTextAffinity_Upstream;
            float along = piece.along + layoutTextCaretAlong(tree, fragment, b);
            out.push(PrLayoutLineStop{{name, b}, affinity, along});
        }
        if (lone || b >= end)
            break;
        b = uint32_t(prUnicodeGraphemeNext(view, b));
    }
    if ((fragment->flags & LayoutFragmentFlag_Reversed) != 0) {
        for (uint32_t i = first, j = out.count; i + 1 < j; ++i) {
            --j;
            PrLayoutLineStop kept = out.data[i];
            out.data[i] = out.data[j];
            out.data[j] = kept;
        }
    }
    if (first != 0 && first < out.count) {
        const PrLayoutLineStop& before = out.data[first - 1];
        PrLayoutLineStop& after = out.data[first];
        // One place has one `along`, though each fragment is placed in layout units.
        if (prF32Abs(before.along - after.along) < kLineStopSamePlace)
            after.along = before.along;
        if (before.position.node == after.position.node && before.position.offset == after.position.offset &&
                before.along == after.along) {
            out.data[first - 1].affinity = PrTextAffinity_Downstream;
            for (uint32_t i = first + 1; i < out.count; ++i)
                out.data[i - 1] = out.data[i];
            --out.count;
        }
    }
}

// Returns the direction of the paragraph around `position` under unicode-bidi: plaintext, which its first strong
// character decides (css-writing-modes-4/#unicode-bidi), or `fallback` if it has none.
PrTextDirection plaintextDirection(const PrLayoutTree* tree, PrLayoutTextPosition position, PrTextDirection fallback) {
    PrStringView text = prLayoutNodeText(tree, position.node);
    uint32_t start = position.offset < text.size ? position.offset : uint32_t(text.size);
    while (start > 0 && text.data[start - 1] != '\n')
        --start;
    uint32_t end = start;
    while (end < text.size && text.data[end] != '\n')
        ++end;
    switch (prUnicodeBidiFirstStrong(PrStringView{text.data + start, end - start})) {
        case PrUnicodeBidiStrong_Left: return PrTextDirection_Ltr;
        case PrUnicodeBidiStrong_Right: return PrTextDirection_Rtl;
        default: return fallback;
    }
}

// Returns the text node next to `text` in the subtree of `root` that `filter` keeps, walking by `step`. Writes whether
// nothing that separates lines lies between them to `contiguous`; a walk from a node that is not text is never
// contiguous.
template <typename Step>
PrLayoutNode adjacentText(const PrLayoutTree* tree, PrLayoutNode root, PrLayoutNode text,
        const PrLayoutNodeFilter* PR_NULLABLE filter, bool* contiguous, Step step) {
    *contiguous = false;
    if (!prLayoutNodeIsValid(tree, root) || !prLayoutNodeIsValid(tree, text))
        return kPrLayoutNodeNone;
    LayoutNodeIndex top = uint32_t(root);
    LayoutNodeIndex from = uint32_t(text);
    bool separated = layoutTreeNode(tree, from).kind != PrLayoutNodeKind_Text;
    for (LayoutNodeIndex at = step(tree, from, top); at != kPrLayoutNodeNone; at = step(tree, at, top)) {
        PrLayoutNodeKind kind = layoutTreeNode(tree, at).kind;
        if (kind == PrLayoutNodeKind_Text) {
            if (!laidOut(tree, at) || layoutCachePlacement(tree->cache, at).parent == kPrLayoutNodeNone ||
                    skipsText(tree, at, filter))
                continue;
            *contiguous = !separated &&
                layoutCachePlacement(tree->cache, at).parent == layoutCachePlacement(tree->cache, from).parent;
            return layoutNodeName(tree, at);
        }
        if (kind == PrLayoutNodeKind_LineBreak || !layoutIsInlineBox(tree, at))
            separated = true;
    }
    return kPrLayoutNodeNone;
}

// Writes the clip that the placed box `at`, whose fragment is `fragment`, applies to its content, in viewport
// coordinates (prLayoutNodeContentClip). Returns false if the box clips nothing.
bool contentClipOf(const LayoutTree* tree, LayoutNodeIndex at, const LayoutFragment* fragment, PrLayoutRect* out) {
    LayoutClips clips = layoutFragmentClips(tree, fragment);
    bool clipped = layoutFragmentClipped(tree, fragment);
    if (!clips.x && !clips.y && !clipped)
        return false;
    Mapping m{.transform = prDAffine2Identity(), .painted = true, .sticky = true};
    fromBox(tree, at, m);
    PrLayoutRect clip = mapped(m, layoutOverflowClipEdge(tree, fragment, kLayoutVecZero));
    if (!clips.x) {
        clip.left = layoutUnit(-kLayoutClipUnbounded.raw);
        clip.right = kLayoutClipUnbounded;
    }
    if (!clips.y) {
        clip.top = layoutUnit(-kLayoutClipUnbounded.raw);
        clip.bottom = kLayoutClipUnbounded;
    }
    if (clipped)
        clip = layoutRectIntersect(clip,
            mapped(m, layoutClipRect(tree, at, layoutRectAt(kLayoutVecZero, fragment->extent))));
    *out = clip;
    return true;
}

// Returns the nearest box around the box of `node` whose box style `accepts` accepts, following a box out of flow to
// its containing block (css-position-3/#def-cb), or kPrLayoutNodeNone. A document's root, such as the viewport's, is
// never one (layoutIsDocumentRoot).
template <typename Accepts>
PrLayoutNode nearestContainer(const LayoutTree* tree, PrLayoutNode node, Accepts accepts) {
    LayoutNodeIndex at = layoutNodeIndex(tree, node);
    while (at != kPrLayoutNodeNone) {
        LayoutNodeIndex around = layoutTreeNode(tree, at).parent;
        if (layoutIsOutOfFlow(tree, at))
            layoutNodeHolder(tree, at, &around);
        at = around;
        if (at == kPrLayoutNodeNone || layoutIsDocumentRoot(tree, at))
            continue;
        const LayoutTreeNode& n = layoutTreeNode(tree, at);
        if (layoutKindIsElement(n.kind) && accepts(layoutBoxStyle(tree->styles, n.style)))
            return layoutNodeName(tree, at);
    }
    return kPrLayoutNodeNone;
}

// Returns true if a line of `fragment`, or of an anonymous block box inside it, ends in an ellipsis.
bool holdsEllipsis(const LayoutFragment* fragment) {
    for (uint32_t i = 0; i < fragment->childCount; ++i) {
        const LayoutFragment* child = fragment->children[i].fragment;
        if (child->kind == LayoutFragmentKind_Line && (child->flags & LayoutFragmentFlag_Ellipsis) != 0)
            return true;
        if (child->kind == LayoutFragmentKind_Box && child->node == kPrLayoutNodeNone && holdsEllipsis(child))
            return true;
    }
    return false;
}

// Returns true if two lists of the pieces of a box after its first are the same.
bool sameSplits(Span<const LayoutSplit> a, Span<const LayoutSplit> b) {
    if (a.count() != b.count())
        return false;
    for (uint32_t i = 0; i < a.count(); ++i) {
        if (a[i].fragment != b[i].fragment || a[i].offset != b[i].offset || a[i].holder.box != b[i].holder.box ||
                a[i].holder.piece != b[i].holder.piece)
            return false;
    }
    return true;
}

// Returns true if the box of `node`, to which the placements `placed` give no fragment, is past the clamp point of a
// line-clamp container (layout_clamp.h): the nearest box around it that has a fragment is the container, or a box that
// the clamp cut, by a break or whole (LayoutFragmentFlag_ClampCut), as is every box between that one and the container.
bool pastClamp(const LayoutTree* tree, const LayoutCache& placed, LayoutNodeIndex node) {
    LayoutNodeIndex at = layoutTreeNode(tree, node).parent;
    while (at != kPrLayoutNodeNone && layoutCachePlacement(placed, at).fragment == nullptr)
        at = layoutTreeNode(tree, at).parent;
    for (; at != kPrLayoutNodeNone; at = layoutTreeNode(tree, at).parent) {
        const LayoutTreeNode& n = layoutTreeNode(tree, at);
        if (!layoutKindIsElement(n.kind))
            return false;
        if (layoutClamps(layoutBoxStyle(tree->styles, n.style)))
            return true;
        const LayoutFragment* fragment = layoutCachePlacement(placed, at).fragment;
        if (fragment != nullptr && fragment->broken == 0 && (fragment->flags & LayoutFragmentFlag_ClampCut) == 0)
            return false;
    }
    return false;
}

// Returns the scrolling area of the box `node`, which is not a scroll container, styled by `box` in its used writing
// mode `mode`, whose first fragment is `first` (layoutScrollingArea). A box that fragmentation breaks has the area of
// its pieces stitched together in order along its block axis, as if no break crossed it: each piece starts where the
// one before it reaches (layoutPassedBlockReach), which the content of the next goes on from.
PrLayoutRect stitchedScrollingArea(const LayoutTree* t, LayoutNodeIndex node, const LayoutFragment* first,
        const PrLayoutBoxStyle& box, LayoutMode mode) {
    PrLayoutRect area = layoutScrollingArea(t, first, box, mode);
    Span<const LayoutSplit> pieces = layoutCacheSplits(t->cache, node);
    if (pieces.count() == 0)
        return area;
    PrLayoutRect firstPadding = layoutPaddingBox(t, first, box);
    PrRectSide end = layoutPhysicalSide(mode, LayoutSide_BlockEnd);
    PrLayoutUnit along = layoutPassedBlockReach(t, first, mode);
    for (const LayoutSplit& piece : pieces) {
        const LayoutFragment* fragment = piece.fragment;
        PrLayoutUnit size = layoutLogicalSize(mode, fragment->extent).blockSize;
        // The piece's border box in the stitched border box of the first.
        PrLayoutVec at = kLayoutVecZero;
        if (end == PrRectSide_Bottom)
            at.y = along;
        else if (end == PrRectSide_Right)
            at.x = along;
        else if (end == PrRectSide_Left)
            at.x = first->extent.x - along - size;
        else
            at.y = first->extent.y - along - size;
        PrLayoutRect padding = layoutPaddingBox(t, fragment, box);
        PrLayoutVec shift = at + PrLayoutVec{padding.left - firstPadding.left, padding.top - firstPadding.top};
        area = layoutRectUnion(area, layoutRectMoved(layoutScrollingArea(t, fragment, box, mode), shift));
        along = along + layoutPassedBlockReach(t, fragment, mode);
    }
    return area;
}

} // namespace

bool layoutNodeLaidOut(const LayoutTree* tree, LayoutNodeIndex node) {
    return laidOut(tree, node);
}

bool layoutNodeIsScrollContainer(const LayoutTree* tree, LayoutNodeIndex node) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    return !layoutIsDocumentRoot(tree, node) && layoutKindIsElement(n.kind) &&
        layoutIsScrollContainer(layoutBoxStyle(tree->styles, n.style));
}

const LayoutFragment* PR_NULLABLE layoutCaretFragment(const LayoutTree* tree, LayoutNodeIndex node, uint32_t offset,
        PrTextAffinity affinity) {
    Mapping m{.transform = prDAffine2Identity()};
    const LayoutFragment* best = nullptr;
    uint32_t nearest = UINT32_MAX;
    textPieces(tree, node, m, [&](const PlacedText& piece) {
        uint32_t distance = caretDistance(piece.fragment, offset, affinity);
        if (distance < nearest) {
            nearest = distance;
            best = piece.fragment;
        }
    });
    return best;
}

void layoutQueriesReset(LayoutQueries& queries) {
    for (uint32_t i = 0; i < queries.lists.count; ++i)
        listIndexRelease(queries.lists.data[i]);
    queries.lists.reset();
    queries.rendered.reset();
    queries.boxes.reset();
    queries.hits.reset();
    queries.freeHits.reset();
    queries.reaches.reset();
    queries.freeReaches.reset();
}

void layoutQueriesRetire(LayoutTree* tree) {
    LayoutQueries& queries = tree->queries;
    for (uint32_t i = 0; i < tree->cache.retired.count; ++i) {
        const LayoutRetired& retired = tree->cache.retired.data[i];
        freeEntry(queries.hits, queries.freeHits, retired.fragment, retired.queried.hit);
        freeEntry(queries.reaches, queries.freeReaches, retired.fragment, retired.queried.reach);
    }
}

void layoutQueriesFindHitAreas(LayoutTree* tree) {
    PR_PERF_SCOPE("layout.hit_areas");
    if (tree->fragment != nullptr)
        hitArea(tree, tree->fragment);
    for (uint32_t i = 0; i < tree->roots.count; ++i) {
        if (tree->roots.data[i].fragment != nullptr)
            hitArea(tree, tree->roots.data[i].fragment);
    }
}

bool layoutQueriesVerify(LayoutTree* tree, uint32_t* node) {
    if (tree->fragment == nullptr)
        return true;
    // The placements that publishing the final tree from scratch gives.
    LayoutCache fresh{};
    layoutCachePlace(fresh, kPrLayoutNodeNone, tree->fragment);
    for (const LayoutTopLayerBox& box : tree->topLayer)
        layoutCachePlace(fresh, kPrLayoutNodeNone, box.fragment);
    for (uint32_t i = 0; i < tree->roots.count; ++i)
        layoutCachePlace(fresh, kPrLayoutNodeNone, tree->roots.data[i].fragment);
    bool same = true;
    for (LayoutNodeIndex at = 0; at < tree->nodes.count && same; ++at) {
        if (tree->nodes.data[at].live && layoutTreeNode(tree, at).kind == PrLayoutNodeKind_LineBreak)
            continue;
        if (!laidOut(tree, at)) {
            // A node not in the final tree is placed by none of its fragments.
            same = layoutCachePlaced(fresh, at) == nullptr;
        } else {
            LayoutPlacement kept = layoutCachePlacement(tree->cache, at);
            LayoutPlacement found = layoutCachePlacement(fresh, at);
            // A text that the last layout gave no fragment is placed by no fragment, and keeps an older layout's
            // placement.
            bool unplaced = layoutTreeNode(tree, at).kind == PrLayoutNodeKind_Text && found.parent == kPrLayoutNodeNone;
            // A box in the final tree is placed with the fragment the tree holds of it, unless the box is past a clamp
            // point.
            bool box = layoutTreeNode(tree, at).kind != PrLayoutNodeKind_Text && !layoutIsInlineBox(tree, at);
            same = unplaced || (kept.parent == found.parent && kept.piece == found.piece &&
                prMemEquals(&kept.offset, &found.offset, sizeof(PrLayoutVec)) && kept.fragment == found.fragment &&
                (!box || found.fragment != nullptr || pastClamp(tree, fresh, at)) &&
                sameSplits(layoutCacheSplits(tree->cache, at), layoutCacheSplits(fresh, at)));
        }
        if (!same)
            *node = at;
    }
    layoutCacheReset(fresh);
    return same;
}

} // namespace pr_impl

using namespace pr_impl;

uint32_t prLayoutNodeBoxes(PrLayoutTree* tree, PrLayoutNode node, PrLayoutCoordinates coordinates,
        PrLayoutRect* PR_NULLABLE out, uint32_t capacity) {
    RawArray<PrLayoutRect>& boxes = tree->queries.boxes;
    boxes.clear();
    if (prLayoutNodeIsValid(tree, node))
        boxesOf(tree, coordinates, uint32_t(node), boxes);
    for (uint32_t i = 0; i < boxes.count && i < capacity; ++i)
        out[i] = boxes.data[i];
    return boxes.count;
}

PrLayoutRect prLayoutNodeBounds(PrLayoutTree* tree, PrLayoutNode node, PrLayoutCoordinates coordinates) {
    RawArray<PrLayoutRect>& boxes = tree->queries.boxes;
    boxes.clear();
    if (prLayoutNodeIsValid(tree, node))
        boxesOf(tree, coordinates, uint32_t(node), boxes);
    if (boxes.count == 0)
        return PrLayoutRect{};
    PrLayoutRect bounds = boxes.data[0];
    for (uint32_t i = 1; i < boxes.count; ++i)
        bounds = layoutRectUnion(bounds, boxes.data[i]);
    return bounds;
}

PrLayoutRect prLayoutNodeReplacedContent(PrLayoutTree* tree, PrLayoutNode node) {
    if (!prLayoutNodeIsValid(tree, node))
        return PrLayoutRect{};
    uint32_t index = layoutNodeIndex(tree, node);
    const LayoutFragment* fragment = layoutCachePlaced(tree->cache, index);
    if (fragment == nullptr || fragment->kind != LayoutFragmentKind_Replaced)
        return PrLayoutRect{};
    return fragment->replaced.content;
}

bool prLayoutNodeContentClip(const PrLayoutTree* tree, PrLayoutNode node, PrLayoutRect* out) {
    if (!prLayoutNodeIsValid(tree, node))
        return false;
    uint32_t index = layoutNodeIndex(tree, node);
    const LayoutFragment* fragment = layoutCachePlaced(tree->cache, index);
    return fragment != nullptr && contentClipOf(tree, index, fragment, out);
}

PrLayoutRect prLayoutNodeShownBounds(PrLayoutTree* tree, PrLayoutNode node) {
    PrLayoutRect shown = prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport);
    auto empty = [](PrLayoutRect r) { return r.right <= r.left || r.bottom <= r.top; };
    if (empty(shown))
        return PrLayoutRect{};
    // Each box that the node's placements pass through clips them to the clip that it applies to its content.
    for (LayoutNodeIndex at = layoutCachePlacement(tree->cache, uint32_t(node)).parent; at != kPrLayoutNodeNone;
            at = layoutCachePlacement(tree->cache, at).parent) {
        const LayoutFragment* fragment = layoutCachePlaced(tree->cache, at);
        if (fragment == nullptr)
            break;
        PrLayoutRect clip{};
        if (contentClipOf(tree, at, fragment, &clip)) {
            shown = layoutRectIntersect(shown, clip);
            if (empty(shown))
                return PrLayoutRect{};
        }
    }
    // A float of a line-clamp container's context, and what it holds, are cut at the container's block-end content edge
    // (kLayoutContainerFloats). Under a transform that does more than move it, the edge is left out.
    if (tree->styles->clampGroups != 0) {
        RawArray<LayoutContainerAt> chain;
        LayoutPositioned positioned = layoutNodePositioned(tree, uint32_t(node));
        layoutContainerChain(tree, LayoutContainerAt{positioned.container, positioned.containerPiece}, chain);
        for (uint32_t i = 0; i < chain.count; ++i) {
            if (!layoutContainerIsFloats(chain.data[i].container))
                continue;
            // The clip is placed from the piece of the container's box that holds what it clips.
            LayoutNodeIndex box = layoutContainerBox(chain.data[i].container);
            PrLayoutVec offset = kLayoutVecZero;
            const LayoutFragment* piece = layoutCacheSplit(tree->cache, box, chain.data[i].piece, &offset);
            Mapping m{.transform = prDAffine2Identity(), .painted = true, .sticky = true};
            fromPiece(tree, box, piece, offset, m);
            const PrDAffine2& t = m.transform;
            if (m.projected || t.a != 1 || t.b != 0 || t.c != 0 || t.d != 1)
                continue;
            PrLayoutVec at{prLayoutUnitFromPxDouble(t.e), prLayoutUnitFromPxDouble(t.f)};
            shown = layoutRectIntersect(shown, layoutFloatsClip(tree, chain.data[i], at));
        }
        chain.reset();
        if (empty(shown))
            return PrLayoutRect{};
    }
    PrLayoutRect viewport = layoutRectAt(kLayoutVecZero, tree->viewport);
    if (tree->fragment != nullptr)
        viewport = layoutViewportPort(tree, tree->fragment);
    shown.left = layoutUnitMax(shown.left, viewport.left);
    shown.top = layoutUnitMax(shown.top, viewport.top);
    shown.right = layoutUnitMin(shown.right, viewport.right);
    shown.bottom = layoutUnitMin(shown.bottom, viewport.bottom);
    return empty(shown) ? PrLayoutRect{} : shown;
}

bool prLayoutNodeLocalPoint(PrLayoutTree* tree, PrLayoutNode node, PrLayoutVec point, PrLayoutVec* out) {
    if (!prLayoutNodeIsValid(tree, node))
        return false;
    RawArray<PrLayoutRect>& boxes = tree->queries.boxes;
    RawArray<PrDMatrix3> stages;
    boxes.clear();
    Mapping m{.transform = prDAffine2Identity(), .painted = true, .sticky = true, .stages = &stages};
    boxesIn(tree, uint32_t(node), m, boxes);
    bool reached = boxes.count != 0;
    PrDVec2 at{prLayoutUnitToPxDouble(point.x), prLayoutUnitToPxDouble(point.y)};
    if (reached) {
        flush(m);
        // Back through each stage, from the viewport toward the box. A projective stage's inverse gives w the sign that
        // the stage gives the point it maps, so a point that a stage puts behind the eye fails to map back.
        for (uint32_t i = stages.count; i-- != 0 && reached;) {
            PrDMatrix3 inverse{};
            reached = prDMatrix3Invert(&stages.data[i], &inverse) && prDMatrix3MapPoint(&inverse, at, &at);
        }
    }
    if (reached) {
        PrLayoutRect first = boxes.data[0];
        *out = PrLayoutVec{
            prLayoutUnitFromPxRoundDouble(at.x - prLayoutUnitToPxDouble(first.left)),
            prLayoutUnitFromPxRoundDouble(at.y - prLayoutUnitToPxDouble(first.top)),
        };
    }
    stages.reset();
    return reached;
}

bool prLayoutNodeMapFromBox(PrLayoutTree* tree, PrLayoutNode node, PrDVec2* PR_NULLABLE points, uint32_t count) {
    if (!prLayoutNodeIsValid(tree, node))
        return false;
    RawArray<PrLayoutRect>& boxes = tree->queries.boxes;
    RawArray<PrDMatrix3> stages;
    boxes.clear();
    Mapping m{.transform = prDAffine2Identity(), .painted = true, .sticky = true, .stages = &stages};
    boxesIn(tree, uint32_t(node), m, boxes);
    bool reached = boxes.count != 0;
    if (reached) {
        flush(m);
        PrLayoutRect first = boxes.data[0];
        PrDVec2 origin{prLayoutUnitToPxDouble(first.left), prLayoutUnitToPxDouble(first.top)};
        for (uint32_t k = 0; k < count && reached; ++k) {
            PrDVec2 at{points[k].x + origin.x, points[k].y + origin.y};
            // From the box toward the viewport, the stages in the order that they were composed.
            for (uint32_t i = 0; i < stages.count && reached; ++i)
                reached = prDMatrix3MapPoint(&stages.data[i], at, &at);
            points[k] = at;
        }
    }
    stages.reset();
    return reached;
}

PrLayoutVec prLayoutNodeContentExtent(const PrLayoutTree* tree, PrLayoutNode node) {
    const LayoutTree* t = tree;
    const LayoutFragment* fragment = placedBoxOf(tree, node);
    if (fragment == nullptr)
        return PrLayoutVec{};
    LayoutNodeIndex index = uint32_t(node);
    if (fragment->kind == LayoutFragmentKind_Replaced)
        return PrLayoutVec{layoutRectWidth(fragment->replaced.content), layoutRectHeight(fragment->replaced.content)};
    // Padding on every side resolves against the containing block's inline size (css-box-4/#padding-physical).
    const PrLayoutBoxStyle& box = layoutBoxStyle(t->styles, layoutTreeNode(t, index).style);
    PrLayoutUnit base = layoutUnitMax(kLayoutUnitZero, fragment->box.containingInline);
    PrLayoutUnit edges[PrRectSide_Count];
    for (uint32_t side = 0; side < PrRectSide_Count; ++side)
        edges[side] = box.border[side] + layoutUnitMax(kLayoutUnitZero, layoutResolve(t->styles, box.padding[side], base));
    return PrLayoutVec{
        layoutUnitMax(kLayoutUnitZero, fragment->extent.x - edges[PrRectSide_Left] - edges[PrRectSide_Right]),
        layoutUnitMax(kLayoutUnitZero, fragment->extent.y - edges[PrRectSide_Top] - edges[PrRectSide_Bottom]),
    };
}

PrLayoutUnit prLayoutNodeContentBlockSize(PrLayoutTree* tree, PrLayoutNode node) {
    const LayoutTree* t = tree;
    const LayoutFragment* first = placedBoxOf(tree, node);
    if (first == nullptr)
        return layoutUnit(-1);
    LayoutNodeIndex index = uint32_t(node);
    LayoutMode mode = layoutOwnMode(t, index);
    bool horizontal = layoutIsHorizontal(mode);
    PrRectSide sides[] =
        {layoutPhysicalSide(mode, LayoutSide_BlockStart), layoutPhysicalSide(mode, LayoutSide_BlockEnd)};
    auto contentOf = [&](const LayoutFragment* fragment) {
        PrLayoutUnit size = horizontal ? fragment->extent.y : fragment->extent.x;
        if (fragment->kind == LayoutFragmentKind_Replaced) {
            PrLayoutRect content = fragment->replaced.content;
            return horizontal ? layoutRectHeight(content) : layoutRectWidth(content);
        }
        // Padding on every side resolves against the containing block's inline size (css-box-4/#padding-physical).
        PrLayoutStyleIndex style = layoutTreeNode(t, index).style;
        const PrLayoutBoxStyle& box = layoutBoxStyle(t->styles, style);
        PrLayoutUnit base = layoutUnitMax(kLayoutUnitZero, fragment->box.containingInline);
        LayoutSideFlags sliced = layoutFragmentSliced(t->styles, style, fragment);
        for (PrRectSide side : sides) {
            if ((sliced & (1u << side)) == 0)
                size =
                    size - box.border[side] - layoutUnitMax(kLayoutUnitZero, layoutResolve(t->styles, box.padding[side], base));
        }
        return layoutUnitMax(kLayoutUnitZero, size);
    };
    PrLayoutUnit total = contentOf(first);
    for (const LayoutSplit& split : layoutCacheSplits(t->cache, index))
        total = total + contentOf(split.fragment);
    return total;
}

PrLayoutUnit prLayoutNodeContainingInlineSize(const PrLayoutTree* tree, PrLayoutNode node) {
    const LayoutFragment* fragment = placedBoxOf(tree, node);
    if (fragment == nullptr || fragment->kind != LayoutFragmentKind_Box)
        return layoutUnit(-1);
    return layoutUnitMax(kLayoutUnitZero, fragment->box.containingInline);
}

uint32_t prLayoutNodeGridTrackSizes(const PrLayoutTree* tree, PrLayoutNode node, PrLayoutGridAxis axis,
        PrLayoutUnit* PR_NULLABLE out, uint32_t capacity) {
    const LayoutFragment* fragment = placedBoxOf(tree, node);
    if (fragment == nullptr || (fragment->flags & LayoutFragmentFlag_Grid) == 0)
        return 0;
    LayoutGridAxisTracks tracks = layoutFragmentGridTracks(fragment, axis);
    for (uint32_t t = 0; t < tracks.count && t < capacity; ++t)
        out[t] = tracks.sizes[t];
    return tracks.count;
}

uint32_t prLayoutNodeGridLineNames(const PrLayoutTree* tree, PrLayoutNode node, PrLayoutGridAxis axis,
        PrLayoutGridLineName* PR_NULLABLE out, uint32_t capacity) {
    const LayoutTree* t = tree;
    const LayoutFragment* fragment = placedBoxOf(tree, node);
    if (fragment == nullptr || (fragment->flags & LayoutFragmentFlag_Grid) == 0)
        return 0;
    LayoutGridAxisTracks tracks = layoutFragmentGridTracks(fragment, axis);
    const PrLayoutGridStyle& grid = layoutGridStyle(t->styles, layoutTreeNode(t, uint32_t(node)).style);
    PrLayoutGridTracksIndex index = axis == PrLayoutGridAxis_Columns ? grid.templateColumns : grid.templateRows;
    const LayoutGridTracksEntry& list = layoutGridTracksAt(&t->styles->grids, index);
    // The names come in the order of their lines: those before the automatic repetition and at its start, those of each
    // repetition, which give an inner line the names that end one repetition before those that start the next, and
    // those at the repetition's end and after it.
    uint32_t count = 0;
    auto add = [&](uint32_t line, PrLayoutName name) {
        if (count < capacity)
            out[count] = PrLayoutGridLineName{uint32_t(int32_t(line) + tracks.explicitStart), name};
        ++count;
    };
    if (tracks.subgridded) {
        layoutGridTracksEachSubgridName(list, tracks.count, add);
        return count;
    }
    uint32_t repetitions = list.repeat != PrLayoutGridRepeat_None ? tracks.repetitions : 0;
    uint32_t shift = repetitions != 0 ? list.repeatCount * (repetitions - 1) : 0;
    for (uint32_t i = 0; i < list.nameCount; ++i) {
        if (repetitions == 0 || list.names[i].line <= list.repeatStart)
            add(list.names[i].line, list.names[i].name);
    }
    for (uint32_t r = 0; r < repetitions; ++r) {
        for (uint32_t i = 0; i < list.repeatNameCount; ++i)
            add(list.repeatStart + r * list.repeatCount + list.repeatNames[i].line, list.repeatNames[i].name);
    }
    for (uint32_t i = 0; i < list.nameCount && repetitions != 0; ++i) {
        if (list.names[i].line > list.repeatStart)
            add(list.names[i].line + shift, list.names[i].name);
    }
    return count;
}

bool prLayoutNodeGridIsSubgridded(const PrLayoutTree* tree, PrLayoutNode node, PrLayoutGridAxis axis) {
    const LayoutFragment* fragment = placedBoxOf(tree, node);
    if (fragment == nullptr || (fragment->flags & LayoutFragmentFlag_Grid) == 0)
        return false;
    return layoutFragmentGridTracks(fragment, axis).subgridded;
}

PrStringView prLayoutNameText(const PrLayoutTree* tree, PrLayoutName name) {
    const LayoutTree* t = tree;
    if (name == kPrLayoutNameNone || name > t->styles->grids.names.atoms.count)
        return PrStringView{};
    return atomTableText(&t->styles->grids.names, name - 1);
}

PrStringView prLayoutStringText(const PrLayoutTree* tree, PrLayoutString string) {
    return layoutStylesString(tree->styles, string);
}

PrLayoutUnit prLayoutNodeBorderWidth(const PrLayoutTree* tree, PrLayoutNode node, PrRectSide side) {
    const LayoutTree* t = tree;
    if (!prLayoutNodeIsValid(tree, node))
        return kLayoutUnitZero;
    const LayoutTreeNode& n = layoutTreeNode(t, layoutNodeIndex(t, node));
    if (n.kind == PrLayoutNodeKind_Text)
        return kLayoutUnitZero;
    return layoutBoxStyle(t->styles, n.style).border[side];
}

bool prLayoutNodeTextCaret(PrLayoutTree* tree, PrLayoutNode text, uint32_t offset, PrTextAffinity affinity,
        PrLayoutCoordinates coordinates, PrLayoutRect* out) {
    if (!prLayoutNodeIsValid(tree, text))
        return false;
    Mapping m{
        .transform = prDAffine2Identity(),
        .painted = coordinates == PrLayoutCoordinates_Viewport,
        .sticky = coordinates != PrLayoutCoordinates_Layout,
    };
    PlacedText best{};
    uint32_t nearest = UINT32_MAX;
    textPieces(tree, uint32_t(text), m, [&](const PlacedText& piece) {
        uint32_t distance = caretDistance(piece.fragment, offset, affinity);
        if (distance < nearest) {
            nearest = distance;
            best = piece;
        }
    });
    if (best.fragment == nullptr)
        return false;
    float along = layoutTextCaretAlong(tree, best.fragment, offset);
    *out = mapped(m, layoutTextSpanRect(tree, best.fragment, best.offset, along, along));
    return true;
}

uint32_t prLayoutNodeTextRangeBoxes(PrLayoutTree* tree, PrLayoutNode text, uint32_t start, uint32_t end,
        PrLayoutCoordinates coordinates, PrLayoutRect* PR_NULLABLE out, uint32_t capacity) {
    RawArray<PrLayoutRect>& boxes = tree->queries.boxes;
    boxes.clear();
    if (!prLayoutNodeIsValid(tree, text))
        return 0;
    Mapping m{
        .transform = prDAffine2Identity(),
        .painted = coordinates == PrLayoutCoordinates_Viewport,
        .sticky = coordinates != PrLayoutCoordinates_Layout,
    };
    textPieces(tree, uint32_t(text), m, [&](const PlacedText& piece) {
        const LayoutFragment* fragment = piece.fragment;
        uint32_t from = layoutTextStart(fragment);
        uint32_t to = fragment->text.end;
        from = start > from ? start : from;
        to = end < to ? end : to;
        if (from >= to || (fragment->flags & LayoutFragmentFlag_Break) != 0)
            return;
        boxes.push(layoutTextSpanRect(tree, fragment, piece.offset, layoutTextCaretAlong(tree, fragment, from),
            layoutTextCaretAlong(tree, fragment, to)));
    });
    for (uint32_t i = 0; i < boxes.count; ++i)
        boxes.data[i] = mapped(m, boxes.data[i]);
    for (uint32_t i = 0; i < boxes.count && i < capacity; ++i)
        out[i] = boxes.data[i];
    return boxes.count;
}

bool prLayoutNodeEndsInEllipsis(PrLayoutTree* tree, PrLayoutNode element) {
    if (!prLayoutNodeIsValid(tree, element))
        return false;
    LayoutNodeIndex index = layoutNodeIndex(tree, element);
    const LayoutFragment* fragment = layoutCachePlaced(tree->cache, index);
    return fragment != nullptr && holdsEllipsis(fragment) && layoutEllipsisShows(tree, index);
}

PrRawString prLayoutNodeRenderedText(PrLayoutTree* tree, PrLayoutNode root, const PrLayoutNodeFilter* PR_NULLABLE filter) {
    if (!prLayoutNodeIsValid(tree, root))
        return prRawStringEmpty();
    if (tree->queries.renderedLayouts != tree->layouts || tree->queries.rendered.count == 0)
        indexRenderedItems(tree);
    RenderedWalk walk{.tree = tree, .filter = filter != nullptr ? *filter : PrLayoutNodeFilter{}, .inside = true};
    renderedCollectChildren(walk, layoutNodeIndex(tree, root));
    return prTextBufferTake(&walk.out);
}

PrRawString prLayoutRangeRenderedText(PrLayoutTree* tree, PrLayoutNode root, PrLayoutTextPosition start,
        PrLayoutTextPosition end, const PrLayoutNodeFilter* PR_NULLABLE filter) {
    auto within = [&](PrLayoutNode node) {
        if (!prLayoutNodeIsValid(tree, node) || prLayoutNodeKind(tree, node) != PrLayoutNodeKind_Text)
            return false;
        for (PrLayoutNode at = node; at != kPrLayoutNodeNone; at = prLayoutNodeParent(tree, at)) {
            if (at == root)
                return true;
        }
        return false;
    };
    if (!prLayoutNodeIsValid(tree, root) || !within(start.node) || !within(end.node))
        return prRawStringEmpty();
    if (tree->queries.renderedLayouts != tree->layouts || tree->queries.rendered.count == 0)
        indexRenderedItems(tree);
    RenderedWalk walk{
        .tree = tree,
        .filter = filter != nullptr ? *filter : PrLayoutNodeFilter{},
        .ranged = true,
        .start = start,
        .end = end,
    };
    renderedCollectChildren(walk, layoutNodeIndex(tree, root));
    return prTextBufferTake(&walk.out);
}

bool prLayoutTextPositionFromPoint(PrLayoutTree* tree, PrLayoutNode root, PrLayoutVec point,
        PrLayoutCoordinates coordinates, const PrLayoutNodeFilter* PR_NULLABLE filter, PrLayoutTextPosition* out) {
    if (!prLayoutNodeIsValid(tree, root) || tree->fragment == nullptr)
        return false;
    PR_PERF_SCOPE("layout.hit");
    LayoutNodeIndex top = uint32_t(root);
    LayoutNodeIndex walked = top;   // the root of the walk that holds the text
    while (layoutTreeNode(tree, walked).parent != kPrLayoutNodeNone)
        walked = layoutTreeNode(tree, walked).parent;
    const LayoutFragment* fragment = nullptr;
    for (uint32_t i = 0; i < tree->roots.count && fragment == nullptr && walked != tree->root; ++i) {
        if (tree->roots.data[i].node == walked)
            fragment = tree->roots.data[i].fragment;
    }
    if (walked != tree->root && fragment == nullptr)
        return false;
    bool painted = coordinates == PrLayoutCoordinates_Viewport;
    auto walk = [&](auto& visitor) {
        if (walked == tree->root)
            layoutWalk(tree, visitor);
        else
            layoutWalkRoot(tree, fragment, visitor);
    };
    // The text is searched for in the box under the point: the topmost box that `root` holds there, or the nearest box
    // around it that holds text that the search reads, so that a point beside a line, between paragraphs or past the
    // end of a column finds the text of that column, and not of another beside it. A box takes the text in its flow,
    // and not that of the floats and boxes out of flow inside it, which a point finds only over them. Only if `root`
    // has no text in flow does the search take theirs.
    RawArray<uint32_t> hits;
    HitTester tester{};
    tester.tree = tree;
    tester.painted = painted;
    tester.points.push(point);
    tester.out = &hits;
    walk(tester);
    tester.points.reset();
    tester.outside.reset();
    auto holds = [&](LayoutNodeIndex node) {
        for (LayoutNodeIndex at = node; at != kPrLayoutNodeNone; at = layoutTreeNode(tree, at).parent) {
            if (at == top)
                return true;
        }
        return false;
    };
    LayoutNodeIndex scope = top;
    for (uint32_t i = hits.count; i > 0 && scope == top; --i) {
        LayoutNodeIndex hit = hits.data[i - 1];
        if (hit != top && holds(hit))
            scope = layoutTreeNode(tree, hit).kind == PrLayoutNodeKind_Text ? layoutTreeNode(tree, hit).parent : hit;
    }
    hits.reset();
    auto search = [&](LayoutNodeIndex in, bool inFlow) {
        NearestText nearest{};
        nearest.tree = tree;
        nearest.top = in;
        nearest.whole = in == walked;
        nearest.filter = filter;
        nearest.painted = painted;
        nearest.inFlow = inFlow;
        nearest.points.push(PrDVec2{prLayoutUnitToPxDouble(point.x), prLayoutUnitToPxDouble(point.y)});
        walk(nearest);
        nearest.points.reset();
        nearest.unreached.reset();
        if (nearest.found)
            *out = nearest.position;
        return nearest.found;
    };
    for (;; scope = layoutTreeNode(tree, scope).parent) {
        if (search(scope, true))
            return true;
        if (scope == top)
            return search(top, false);
    }
}

bool prLayoutTextOffsetNear(PrLayoutTree* tree, PrLayoutNode text, PrLayoutVec point, uint32_t* offset,
        PrTextAffinity* affinity) {
    PrLayoutTextPosition position{};
    if (!prLayoutTextPositionFromPoint(tree, text, point, PrLayoutCoordinates_Viewport, nullptr, &position))
        return false;
    *offset = position.offset;
    *affinity = PrTextAffinity_Downstream;
    PrRect down{};
    PrRect up{};
    if (caretPx(tree, text, position.offset, PrTextAffinity_Downstream, &down) &&
            caretPx(tree, text, position.offset, PrTextAffinity_Upstream, &up) && down.top != up.top) {
        float y = prLayoutUnitToPx(point.y);
        float toDown = (down.top + down.bottom) / 2 - y;
        float toUp = (up.top + up.bottom) / 2 - y;
        if (toUp * toUp < toDown * toDown)
            *affinity = PrTextAffinity_Upstream;
    }
    return true;
}

void prLayoutNodeLineInfo(const PrLayoutTree* tree, PrLayoutNode text, uint32_t offset, PrLayoutLineInfo* info) {
    *info = PrLayoutLineInfo{};
    if (!prLayoutNodeIsValid(tree, text))
        return;
    LayoutNodeIndex at = layoutTreeNode(tree, uint32_t(text)).parent;
    while (at != kPrLayoutNodeNone && layoutIsInlineBox(tree, at))
        at = layoutTreeNode(tree, at).parent;
    if (at == kPrLayoutNodeNone)
        return;
    PrLayoutStyleIndex style = layoutTreeNode(tree, at).style;
    const PrLayoutFontStyle& font = layoutFontStyle(tree->styles, style);
    info->direction = font.direction;
    info->writingMode = font.writingMode;
    if (layoutBoxStyle(tree->styles, style).unicodeBidi == PrTextBidi_Plaintext)
        info->direction = plaintextDirection(tree, PrLayoutTextPosition{text, offset}, font.direction);
}

uint32_t prLayoutLineStops(PrLayoutTree* tree, PrLayoutNode root, PrLayoutTextPosition position,
        PrTextAffinity affinity, PrLayoutLineStep step, const PrLayoutNodeFilter* PR_NULLABLE filter,
        PrLayoutLineInfo* PR_NULLABLE info, PrLayoutLineStop* PR_NULLABLE out, uint32_t capacity) {
    if (!prLayoutNodeIsValid(tree, root) || !prLayoutNodeIsValid(tree, position.node))
        return 0;
    LayoutNodeIndex wanted = uint32_t(position.node);
    if ((layoutTreeNode(tree, wanted).dirty & LayoutDirtyFlag_Self) != 0)
        return 0;
    LayoutNodeIndex top = uint32_t(root);
    LineQuery q{
        .tree = tree,
        .top = top,
        .filter = filter,
        .whole = layoutTreeNode(tree, top).parent == kPrLayoutNodeNone,
    };
    if (!reads(q, wanted))
        return 0;
    // The line that holds the position is that of the fragment that a caret at the position stands in.
    LineKey held{};
    uint32_t nearest = UINT32_MAX;
    eachLinePiece(q, wanted, [&](const PlacedText& piece, const LineKey& key) {
        uint32_t distance = caretDistance(piece.fragment, position.offset, affinity);
        if (distance < nearest) {
            nearest = distance;
            held = key;
        }
    });
    if (nearest == UINT32_MAX)
        return 0;
    LineKey target = held;
    if ((step == PrLayoutLineStep_Next && !nextLine(q, held, &target)) ||
            (step == PrLayoutLineStep_Previous && !previousLine(q, held, &target)))
        return 0;
    // The line's text fragments are its children in tree order, each at its visual place.
    RawArray<LinePiece> onLine;
    RawArray<LayoutNodeIndex> order;       // the nodes of the line, in content order
    Mapping m{.transform = prDAffine2Identity()};
    fromContent(tree, target.container, m);
    for (uint32_t k = 0; k < target.fragment->childCount; ++k) {
        const LayoutChild& child = target.fragment->children[k];
        const LayoutFragment* fragment = child.fragment;
        if (fragment->kind != LayoutFragmentKind_Text || !reads(q, fragment->node) ||
                layoutCachePlacement(tree->cache, fragment->node).parent != target.container)
            continue;
        PrLayoutRect rect = mapped(m, layoutRectAt(target.at + child.offset, fragment->extent));
        onLine.push(LinePiece{fragment, fragment->node, lineLeftAlong(tree, fragment, rect)});
        if (order.count == 0 || order.data[order.count - 1] != fragment->node)
            order.push(fragment->node);
    }
    // A fragment with no extent comes first of those that start at one place, so that the text it ends comes after it
    // on a line that runs leftward.
    auto length = [&](const LinePiece& piece) { return layoutTextLength(tree, piece.fragment); };
    for (uint32_t i = 1; i < onLine.count; ++i) {
        LinePiece piece = onLine.data[i];
        uint32_t j = i;
        for (; j > 0; --j) {
            const LinePiece& before = onLine.data[j - 1];
            if (before.along < piece.along || (before.along == piece.along && length(before) <= length(piece)))
                break;
            onLine.data[j] = before;
        }
        onLine.data[j] = piece;
    }
    RawArray<PrLayoutLineStop> stops;
    for (uint32_t i = 0; i < onLine.count; ++i)
        appendLineStops(tree, onLine.data[i], stops);
    onLine.reset();
    // The first and last stops in the order of the text, each standing with the text of its line.
    uint64_t lowest = UINT64_MAX;
    uint64_t highest = 0;
    uint32_t startStop = 0;
    uint32_t endStop = 0;
    for (uint32_t i = 0; i < stops.count; ++i) {
        uint32_t rank = 0;
        while (rank + 1 < order.count && layoutNodeName(tree, order.data[rank]) != stops.data[i].position.node)
            ++rank;
        uint64_t key = (uint64_t(rank) << 32) | stops.data[i].position.offset;
        if (key < lowest || (key == lowest && stops.data[i].affinity == PrTextAffinity_Downstream)) {
            lowest = key;
            startStop = i;
        }
        if (key > highest || (key == highest && stops.data[i].affinity == PrTextAffinity_Upstream)) {
            highest = key;
            endStop = i;
        }
    }
    order.reset();
    if (info != nullptr) {
        PrLayoutStyleIndex style = layoutTreeNode(tree, target.container).style;
        const PrLayoutFontStyle& font = layoutFontStyle(tree->styles, style);
        *info = PrLayoutLineInfo{
            .direction = font.direction,
            .writingMode = font.writingMode,
            .startStop = startStop,
            .endStop = endStop,
            .bounds = target.rect,
        };
        if (layoutBoxStyle(tree->styles, style).unicodeBidi == PrTextBidi_Plaintext && stops.count != 0)
            info->direction = plaintextDirection(tree, stops.data[0].position, font.direction);
    }
    for (uint32_t i = 0; i < stops.count && i < capacity; ++i)
        out[i] = stops.data[i];
    uint32_t count = stops.count;
    stops.reset();
    return count;
}

PrLayoutNode prLayoutNodeTextNext(const PrLayoutTree* tree, PrLayoutNode root, PrLayoutNode text,
        const PrLayoutNodeFilter* PR_NULLABLE filter, bool* contiguous) {
    return adjacentText(tree, root, text, filter, contiguous, subtreeNext);
}

PrLayoutNode prLayoutNodeTextPrevious(const PrLayoutTree* tree, PrLayoutNode root, PrLayoutNode text,
        const PrLayoutNodeFilter* PR_NULLABLE filter, bool* contiguous) {
    return adjacentText(tree, root, text, filter, contiguous, subtreePrevious);
}

int32_t prLayoutNodeOrder(const PrLayoutTree* tree, PrLayoutNode a, PrLayoutNode b) {
    if (a == b)
        return 0;
    LayoutNodeIndex x = layoutNodeIndex(tree, a);
    LayoutNodeIndex y = layoutNodeIndex(tree, b);
    auto depthOf = [&](LayoutNodeIndex node) {
        uint32_t depth = 0;
        for (LayoutNodeIndex at = layoutTreeNode(tree, node).parent; at != kPrLayoutNodeNone;
                at = layoutTreeNode(tree, at).parent)
            ++depth;
        return depth;
    };
    uint32_t dx = depthOf(x);
    uint32_t dy = depthOf(y);
    // Raises the deeper node to the other's depth. A node comes before its descendants.
    for (; dx > dy; --dx) {
        x = layoutTreeNode(tree, x).parent;
        if (x == y)
            return 1;
    }
    for (; dy > dx; --dy) {
        y = layoutTreeNode(tree, y).parent;
        if (y == x)
            return -1;
    }
    while (layoutTreeNode(tree, x).parent != layoutTreeNode(tree, y).parent) {
        x = layoutTreeNode(tree, x).parent;
        y = layoutTreeNode(tree, y).parent;
    }
    if (layoutTreeNode(tree, x).parent == kPrLayoutNodeNone)
        return x < y ? -1 : 1;
    // Siblings: steps on from both at once, so that the walk ends at the later one's distance from the other or from
    // the last sibling, whichever is nearer.
    for (LayoutNodeIndex p = x, q = y;;) {
        p = layoutTreeNode(tree, p).next;
        if (p == y || q == kPrLayoutNodeNone)
            return -1;
        q = layoutTreeNode(tree, q).next;
        if (q == x || p == kPrLayoutNodeNone)
            return 1;
    }
}

PrLayoutNode prLayoutNodeRevealStep(PrLayoutTree* tree, PrLayoutNode from, PrLayoutRect* rect, PrLayoutScrollVec* offset) {
    if (!prLayoutNodeIsValid(tree, from))
        return kPrLayoutNodeNone;
    for (PrLayoutNode at = prLayoutNodeParent(tree, from); at != kPrLayoutNodeNone; at = prLayoutNodeParent(tree, at)) {
        // The scrolling area of a box that is no scroll container reads each of its children.
        PrLayoutScrollInfo info{};
        if (!layoutNodeIsScrollContainer(tree, layoutNodeIndex(tree, at)) || !prLayoutNodeScrollInfo(tree, at, &info))
            continue;
        // The scrollport in viewport coordinates, past the room that a scrollbar takes at the left or the top, inset by
        // the container's scroll padding to where a scroll places what it brings into view.
        PrLayoutRect border = prLayoutNodeBounds(tree, at, PrLayoutCoordinates_Viewport);
        PrLayoutUnit padding[PrRectSide_Count] = {};
        prLayoutNodeScrollPadding(tree, at, padding);
        PrLayoutRect port{
            .left = {border.left.raw + info.portOffset.x.raw + padding[PrRectSide_Left].raw},
            .top = {border.top.raw + info.portOffset.y.raw + padding[PrRectSide_Top].raw},
            .right = {border.left.raw + info.portOffset.x.raw + info.portExtent.x.raw - padding[PrRectSide_Right].raw},
            .bottom = {border.top.raw + info.portOffset.y.raw + info.portExtent.y.raw - padding[PrRectSide_Bottom].raw},
        };
        auto shift = [](int32_t lo, int32_t hi, int32_t portLo, int32_t portHi) -> int32_t {
            if (lo < portLo)
                return lo - portLo;
            if (hi > portHi)
                return hi - portHi < lo - portLo ? hi - portHi : lo - portLo;
            return 0;
        };
        int32_t dx = shift(rect->left.raw, rect->right.raw, port.left.raw, port.right.raw);
        int32_t dy = shift(rect->top.raw, rect->bottom.raw, port.top.raw, port.bottom.raw);
        if (dx == 0 && dy == 0)
            continue;
        *offset = prLayoutScrollClamp(info.offset + PrLayoutScrollVec{dx, dy}, info.range);
        // The rectangle moves with the content that the container scrolled, for the containers around it, which is no
        // further than the distance that brought it into view.
        int32_t movedX = int32_t(offset->x - info.offset.x);
        int32_t movedY = int32_t(offset->y - info.offset.y);
        rect->left.raw -= movedX;
        rect->right.raw -= movedX;
        rect->top.raw -= movedY;
        rect->bottom.raw -= movedY;
        return at;
    }
    return kPrLayoutNodeNone;
}

bool prLayoutNodeHoldsAbsolute(const PrLayoutTree* tree, PrLayoutNode node) {
    return layoutHoldsAbsolute(tree, layoutNodeIndex(tree, node));
}

bool prLayoutNodeHoldsFixed(const PrLayoutTree* tree, PrLayoutNode node) {
    return layoutHoldsFixed(tree, layoutNodeIndex(tree, node));
}

uint32_t prLayoutTreeHitTest(PrLayoutTree* tree, PrLayoutVec point, PrLayoutNode* PR_NULLABLE out, uint32_t capacity) {
    PR_PERF_SCOPE("layout.hit");
    RawArray<uint32_t> hits;
    HitTester tester{};
    tester.tree = tree;
    tester.points.push(point);
    tester.out = &hits;
    layoutWalk(tree, tester);
    tester.points.reset();
    tester.outside.reset();
    uint32_t count = topmostOnce(tree, hits, out, capacity);
    hits.reset();
    return count;
}

uint32_t prLayoutNodeHitTest(PrLayoutTree* tree, PrLayoutNode root, PrLayoutVec point,
        PrLayoutNode* PR_NULLABLE out, uint32_t capacity) {
    LayoutNodeIndex index = layoutNodeIndex(tree, root);
    const LayoutFragment* fragment = nullptr;
    for (uint32_t i = 0; i < tree->roots.count && fragment == nullptr; ++i) {
        if (tree->roots.data[i].node == index)
            fragment = tree->roots.data[i].fragment;
    }
    if (fragment == nullptr || fragment->childCount == 0)
        return 0;
    PR_PERF_SCOPE("layout.hit");
    RawArray<uint32_t> hits;
    HitTester tester{};
    tester.tree = tree;
    tester.points.push(point);
    tester.out = &hits;
    layoutWalkRoot(tree, fragment, tester);
    tester.points.reset();
    tester.outside.reset();
    uint32_t count = topmostOnce(tree, hits, out, capacity);
    hits.reset();
    return count;
}

bool prLayoutNodeScrollInfo(PrLayoutTree* tree, PrLayoutNode element, PrLayoutScrollInfo* out) {
    LayoutTree* t = tree;
    uint32_t index = layoutNodeIndex(t, element);
    const LayoutFragment* viewport = t->fragment;
    if (index == kPrLayoutNodeNone) {
        PrLayoutScrollInfo info{};
        PrLayoutRect port = layoutRectAt(kLayoutVecZero, t->viewport);
        info.extent = t->viewport;
        info.content = port;
        if (viewport != nullptr) {
            port = layoutViewportPort(t, viewport);
            info.extent = viewport->extent;
            info.content = layoutViewportContent(t, viewport);
            info.scrollbars = viewport->box.scrollbars;
        }
        info.portOffset = PrLayoutVec{port.left, port.top};
        info.portExtent = PrLayoutVec{layoutRectWidth(port), layoutRectHeight(port)};
        PrLayoutRect range = layoutScrollRange(info.portExtent, info.content);
        info.range = prLayoutScrollRangeFromRect(range);
        info.offset = prLayoutScrollVecFromVec(layoutScrollClamp(t->viewportScroll, range));
        PrLayoutBoxStyle overflow;
        if (t->root != kPrLayoutNodeNone)
            overflow = layoutBoxStyle(t->styles, layoutTreeNode(t, t->root).style);
        else
            overflow = prLayoutBoxStyleDefault();
        // A root that clips an axis makes that axis of the viewport hidden (css-overflow-3/#overflow-propagation).
        bool x = overflow.overflowX != PrLayoutOverflow_Hidden && overflow.overflowX != PrLayoutOverflow_Clip;
        bool y = overflow.overflowY != PrLayoutOverflow_Hidden && overflow.overflowY != PrLayoutOverflow_Clip;
        info.userAxes = PrLayoutScrollFlags((x ? PrLayoutScrollFlag_X : 0) | (y ? PrLayoutScrollFlag_Y : 0));
        PrLayoutBoxStyle scrolled = overflow;
        scrolled.overflowX = x ? PrLayoutOverflow_Auto : PrLayoutOverflow_Hidden;
        scrolled.overflowY = y ? PrLayoutOverflow_Auto : PrLayoutOverflow_Hidden;
        info.chainAxes = layoutChainAxes(scrolled);
        info.scrollContainer = true;
        *out = info;
        return true;
    }
    const LayoutTreeNode& n = layoutTreeNode(t, index);
    const LayoutFragment* fragment = n.kind != PrLayoutNodeKind_Text ? layoutCachePlaced(t->cache, index) : nullptr;
    if (fragment == nullptr)
        return false;
    const PrLayoutBoxStyle& box = layoutBoxStyle(t->styles, n.style);
    PrLayoutScrollInfo info{};
    PrLayoutRect padding = layoutPaddingBox(t, fragment, box);
    info.extent = fragment->extent;
    info.portOffset = PrLayoutVec{padding.left, padding.top};
    info.portExtent = PrLayoutVec{layoutRectWidth(padding), layoutRectHeight(padding)};
    info.scrollContainer = layoutNodeIsScrollContainer(t, index);
    if (info.scrollContainer) {
        info.content = layoutScrollContent(t, fragment, box);
        PrLayoutRect shown = layoutBoxScrollRange(box, info.portExtent, info.content);
        info.range = layoutNodeScrollRange(t, index, box, info.portExtent, shown);
        info.offset = prLayoutScrollClamp(layoutNodeScrollOffset(t, index), info.range);
        info.userAxes = layoutUserAxes(box);
        info.chainAxes = layoutChainAxes(box);
        if (fragment->kind == LayoutFragmentKind_Box)
            info.scrollbars = fragment->box.scrollbars;
    } else {
        info.content = stitchedScrollingArea(t, index, fragment, box, layoutOwnMode(t, index));
    }
    *out = info;
    return true;
}

bool prLayoutNodeScrollPadding(PrLayoutTree* tree, PrLayoutNode element, PrLayoutUnit* out) {
    PrLayoutScrollInfo info{};
    if (!prLayoutNodeScrollInfo(tree, element, &info) || !info.scrollContainer)
        return false;
    const LayoutTree* t = tree;
    LayoutNodeIndex index = element == kPrLayoutNodeNone ? t->root : layoutNodeIndex(t, element);
    PrLayoutScrollStyle initial = prLayoutScrollStyleDefault();
    const PrLayoutScrollStyle& scroll =
        index != kPrLayoutNodeNone ? layoutScrollStyle(t->styles, layoutTreeNode(t, index).style) : initial;
    for (PrRectSide side = 0; side < PrRectSide_Count; ++side) {
        bool vertical = side == PrRectSide_Top || side == PrRectSide_Bottom;
        out[side] = prLayoutLengthResolve(tree, scroll.padding[side], vertical ? info.portExtent.y : info.portExtent.x);
    }
    return true;
}

bool prLayoutNodeFixedToViewport(const PrLayoutTree* tree, PrLayoutNode node) {
    const LayoutTree* t = tree;
    for (LayoutNodeIndex at = layoutNodeIndex(t, node); at != kPrLayoutNodeNone;) {
        LayoutNodeIndex around = layoutTreeNode(t, at).parent;
        if (layoutIsOutOfFlow(t, at)) {
            layoutNodeHolder(t, at, &around);
            if (around == kPrLayoutNodeNone && layoutNodePositionScheme(t, at) == PrLayoutPosition_Fixed)
                return true;
        }
        at = around;
    }
    return false;
}

void prLayoutNodeScrollMargin(const PrLayoutTree* tree, PrLayoutNode element, PrLayoutUnit* out) {
    const LayoutTree* t = tree;
    LayoutNodeIndex index = layoutNodeIndex(t, element);
    PrLayoutScrollStyle initial = prLayoutScrollStyleDefault();
    const PrLayoutScrollStyle& scroll =
        index != kPrLayoutNodeNone ? layoutScrollStyle(t->styles, layoutTreeNode(t, index).style) : initial;
    for (PrRectSide side = 0; side < PrRectSide_Count; ++side)
        out[side] = prLayoutLengthResolve(tree, scroll.margin[side], kLayoutUnitZero);
}

PrLayoutNode prLayoutNodeScrollContainer(const PrLayoutTree* tree, PrLayoutNode node) {
    return nearestContainer(tree, node, [](const PrLayoutBoxStyle& box) { return layoutIsScrollContainer(box); });
}

PrLayoutNode prLayoutNodeClipContainer(const PrLayoutTree* tree, PrLayoutNode node) {
    return nearestContainer(tree, node, [](const PrLayoutBoxStyle& box) {
        LayoutClips clips = layoutClips(box);
        return clips.x || clips.y || box.clipped;
    });
}

PrLayoutNode prLayoutNodeStackingAncestor(const PrLayoutTree* tree, PrLayoutNode node) {
    const LayoutTree* t = tree;
    for (LayoutNodeIndex at = layoutNodeIndex(t, node); at != kPrLayoutNodeNone; at = layoutTreeNode(t, at).parent) {
        if (layoutTreeNode(t, at).parent == kPrLayoutNodeNone)
            break;
        if (layoutNodePaintsWhole(t, at))
            return layoutNodeName(t, at);
    }
    return kPrLayoutNodeNone;
}
