// Boxes: what the style of a node makes of it. This covers the kind of box it generates, how it takes part in the
// layout of its parent, and what it does to painting.

#include "layout/src/layout_box.h"

namespace pr_impl {

namespace {

// Adds to `bounds` the border boxes of the in-flow content of `fragment`, placed at `at`. Descends through anonymous
// boxes, rows and lines to the boxes they hold. Floats, boxes out of flow and placeholders are not in flow
// (CSS2/#positioning-scheme, css-overflow-3/#scrollable).
void addInFlowBounds(const LayoutFragment* fragment, PrLayoutVec at, PrLayoutRect& bounds, bool& any) {
    for (uint32_t i = 0; i < fragment->childCount; ++i) {
        const LayoutChild& child = fragment->children[i];
        const LayoutFragment* f = child.fragment;
        if ((f->flags & (LayoutFragmentFlag_OutOfFlow | LayoutFragmentFlag_Float)) != 0 ||
                !layoutFragmentReachesOverflow(f))
            continue;
        PrLayoutVec offset = at + child.offset;
        bool through = f->kind == LayoutFragmentKind_Line || f->kind == LayoutFragmentKind_Around ||
            (f->kind == LayoutFragmentKind_Box && f->node == kPrLayoutNodeNone);
        if (through) {
            addInFlowBounds(f, offset, bounds, any);
            continue;
        }
        PrLayoutRect box = layoutRectAt(offset, f->extent);
        bounds = any ? layoutRectUnion(bounds, box) : box;
        any = true;
    }
}

// Returns `area` cut at the sides of `port` where the scroll origin of `fragment`, laid out in `mode`, lies. Nothing
// scrolls past those sides. They are the block-start and inline-start sides, or for a flex container its main-start and
// cross-start sides (css-overflow-3/#scroll-origin), which a reverse flex-direction or flex-wrap moves to the end.
PrLayoutRect cutAtOrigin(const LayoutTree* tree, const LayoutFragment* fragment, const PrLayoutBoxStyle& box,
        PrLayoutRect area, PrLayoutRect port, LayoutMode mode) {
    LayoutSide block = LayoutSide_BlockStart;
    LayoutSide inlineSide = LayoutSide_InlineStart;
    if (layoutIsFlexContainer(box) && fragment->node != kPrLayoutNodeNone) {
        const PrLayoutFlexStyle& flex = layoutFlexStyle(tree->styles, layoutTreeNode(tree, fragment->node).style);
        bool row = flex.direction == PrLayoutFlexDirection_Row || flex.direction == PrLayoutFlexDirection_RowReverse;
        bool mainReversed = flex.direction == PrLayoutFlexDirection_RowReverse ||
            flex.direction == PrLayoutFlexDirection_ColumnReverse;
        bool crossReversed = flex.wrap == PrLayoutFlexWrap_WrapReverse;
        bool blockReversed = row ? crossReversed : mainReversed;
        bool inlineReversed = row ? mainReversed : crossReversed;
        block = blockReversed ? LayoutSide_BlockEnd : LayoutSide_BlockStart;
        inlineSide = inlineReversed ? LayoutSide_InlineEnd : LayoutSide_InlineStart;
    }
    const PrRectSide origin[] = {layoutPhysicalSide(mode, block), layoutPhysicalSide(mode, inlineSide)};
    for (PrRectSide side : origin) {
        switch (side) {
            case PrRectSide_Left: area.left = port.left; break;
            case PrRectSide_Top: area.top = port.top; break;
            case PrRectSide_Right: area.right = port.right; break;
            default: area.bottom = port.bottom; break;
        }
    }
    return area;
}

// Returns true if the element `node` establishes a block formatting context for its content where its placement puts it
// (layoutEstablishesContext).
bool establishesContext(const LayoutTree* tree, LayoutNodeIndex node) {
    LayoutNodeIndex up = layoutCachePlacement(tree->cache, node).parent;
    LayoutOuterMode outer{layoutOwnMode(tree, node), kLayoutFontGroupNone};
    if (up != kPrLayoutNodeNone)
        outer = LayoutOuterMode{
            layoutOwnMode(tree, up),
            layoutStyle(tree->styles, layoutTreeNode(tree, up).style).groups[PrLayoutGroup_Font],
        };
    return layoutEstablishesContext(tree, node, layoutBoxStyle(tree->styles, layoutTreeNode(tree, node).style), outer);
}

// Returns true if the box `node`, which establishes a block formatting context, is a line-clamp container whose floats
// it clips. A multi-column container's content is in its column boxes' contexts.
bool clampsFloats(const LayoutTree* tree, LayoutNodeIndex node) {
    PrLayoutStyleIndex style = layoutTreeNode(tree, node).style;
    return layoutBoxStyle(tree->styles, style).continueMode != PrLayoutContinue_Normal &&
        !layoutHasColumns(tree->styles, style);
}

// The block-end side of a line-clamp container's content box, in the space of one of the fragments in its block
// formatting context: the floats of the context reach no further (css-overflow-4/#line-clamp). Each box in flow in the
// context is in the container's mode and font, which a box that establishes a context of its own may leave.
struct FloatsCut {
    PrRectSide side;
    PrLayoutUnit edge;
    LayoutOuterMode outer;
};

// Returns the cut of the floats of `fragment` if it is a line-clamp container's that holds floats it clips, and
// otherwise one on no side. A piece of the container that a fragmentation break ends at its block-end side cuts none:
// its content goes on in the next piece, and only the piece where it ends has a block-end content edge
// (layoutFloatsClip).
FloatsCut floatsCutOf(const LayoutTree* tree, const LayoutFragment* fragment) {
    FloatsCut none{.side = PrRectSide_Count, .edge = kLayoutUnitZero, .outer = {}};
    if (tree->styles->clampGroups == 0 || !layoutFragmentHoldsFloats(fragment) || fragment->node == kPrLayoutNodeNone ||
            !layoutKindIsElement(layoutTreeNode(tree, fragment->node).kind) || !clampsFloats(tree, fragment->node))
        return none;
    PrLayoutStyleIndex style = layoutTreeNode(tree, fragment->node).style;
    PrLayoutRect content = layoutContentBox(tree, fragment, layoutBoxStyle(tree->styles, style));
    LayoutOuterMode outer{
        layoutOwnMode(tree, fragment->node), layoutStyle(tree->styles, style).groups[PrLayoutGroup_Font],
    };
    PrRectSide side = layoutPhysicalSide(outer.mode, LayoutSide_BlockEnd);
    // A piece that a fragmentation break ends has no block-end edge: the content goes on in the next piece.
    if ((fragment->broken & (1u << side)) != 0)
        return none;
    switch (side) {
        case PrRectSide_Top: return FloatsCut{side, content.top, outer};
        case PrRectSide_Right: return FloatsCut{side, content.right, outer};
        case PrRectSide_Bottom: return FloatsCut{side, content.bottom, outer};
        default: return FloatsCut{side, content.left, outer};
    }
}

// Adds to `area` the part of `rect` on the near side of `cut`, if any of it is.
void addCut(PrLayoutRect& area, PrLayoutRect rect, FloatsCut cut) {
    switch (cut.side) {
        case PrRectSide_Top: rect.top = layoutUnitMax(rect.top, cut.edge); break;
        case PrRectSide_Right: rect.right = layoutUnitMin(rect.right, cut.edge); break;
        case PrRectSide_Bottom: rect.bottom = layoutUnitMin(rect.bottom, cut.edge); break;
        case PrRectSide_Left: rect.left = layoutUnitMax(rect.left, cut.edge); break;
        default: break;
    }
    if (rect.left < rect.right && rect.top < rect.bottom)
        area = layoutRectUnion(area, rect);
}

// Returns the area that the box `fragment`, styled by `box`, adds to the overflow of its parent if it clips in an axis
// of `clips` and its content reaches `overflow`, from its top left (layoutPassedOverflow).
PrLayoutRect clippedArea(const LayoutTree* tree, const LayoutFragment* fragment, const PrLayoutBoxStyle& box,
        LayoutClips clips, PrLayoutRect overflow) {
    // In each axis that clips, the area is the box, plus what the content reaches within the overflow clip edge. A
    // scroll container's edge lies within its border box, so only its border box counts.
    PrLayoutRect own = layoutRectAt(kLayoutVecZero, fragment->extent);
    if (layoutIsScrollContainer(box))
        return own;
    PrLayoutRect edge = layoutOverflowClipEdge(tree, fragment, box);
    PrLayoutRect passed = overflow;
    if (clips.x) {
        passed.left = layoutUnitMin(own.left, layoutUnitMax(passed.left, edge.left));
        passed.right = layoutUnitMax(own.right, layoutUnitMin(passed.right, edge.right));
    }
    if (clips.y) {
        passed.top = layoutUnitMin(own.top, layoutUnitMax(passed.top, edge.top));
        passed.bottom = layoutUnitMax(own.bottom, layoutUnitMin(passed.bottom, edge.bottom));
    }
    return passed;
}

// Returns `area` extended by what each child of `fragment`, at `at`, adds to its overflow, with the floats of its block
// formatting context cut at `cut`. Descends through the rows and the boxes in flow in that context that hold its
// floats, whose overflow is their box and their children's, cut where such a box clips.
PrLayoutRect cutReach(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutVec at, FloatsCut cut,
        PrLayoutRect area) {
    for (uint32_t i = 0; i < fragment->childCount; ++i) {
        const LayoutChild& child = fragment->children[i];
        const LayoutFragment* f = child.fragment;
        if (!layoutFragmentReachesOverflow(f))
            continue;
        PrLayoutVec offset = at + child.offset;
        if ((f->flags & LayoutFragmentFlag_Float) != 0) {
            addCut(area, layoutRectMoved(layoutPassedOverflow(tree, f), offset), cut);
            continue;
        }
        if (f->kind == LayoutFragmentKind_Around) {
            area = cutReach(tree, f, offset, cut, layoutRectUnion(area, layoutRectAt(offset, f->extent)));
            continue;
        }
        if (f->kind == LayoutFragmentKind_Box && layoutFragmentHoldsFloats(f) && f->node == kPrLayoutNodeNone) {
            area = cutReach(tree, f, offset, cut, layoutRectUnion(area, layoutRectAt(offset, f->extent)));
            continue;
        }
        if (f->kind == LayoutFragmentKind_Box && layoutFragmentHoldsFloats(f) &&
                layoutKindIsElement(layoutTreeNode(tree, f->node).kind)) {
            const PrLayoutBoxStyle& box = layoutBoxStyle(tree->styles, layoutTreeNode(tree, f->node).style);
            if (!layoutEstablishesContext(tree, f->node, box, cut.outer)) {
                PrLayoutRect reach = cutReach(tree, f, offset, cut, layoutRectAt(offset, f->extent));
                LayoutClips clips = layoutClips(box);
                if (clips.x || clips.y)
                    reach = layoutRectMoved(
                        clippedArea(tree, f, box, clips, layoutRectMoved(reach, kLayoutVecZero - offset)), offset);
                area = layoutRectUnion(area, reach);
                continue;
            }
        }
        area = layoutRectUnion(area, layoutRectMoved(layoutPassedOverflow(tree, f), offset));
    }
    return area;
}

// Returns `area` extended by what each child of `fragment` adds to its overflow, from its top left. The border box of
// the fragment itself is not included, because the scrollable overflow of a box starts from its padding box. The floats
// of a line-clamp container's context reach no further than its block-end content edge (css-overflow-4/#line-clamp). A
// placeholder or an anchor reaches nothing: its box is a child of another fragment, and reaches as far as it does
// there. White space that hangs reaches nothing either.
PrLayoutRect childrenReach(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutRect area) {
    FloatsCut cut = floatsCutOf(tree, fragment);
    if (cut.side != PrRectSide_Count)
        return cutReach(tree, fragment, kLayoutVecZero, cut, area);
    for (uint32_t i = 0; i < fragment->childCount; ++i) {
        const LayoutChild& child = fragment->children[i];
        if (layoutFragmentReachesOverflow(child.fragment))
            area = layoutRectUnion(area, layoutRectMoved(layoutPassedOverflow(tree, child.fragment), child.offset));
    }
    return area;
}

// Returns the container of a node that the viewport holds: outside the content of the viewport for a fixed box, and
// otherwise that content. A paginated tree's fixed box is fixed to its page (pr/layout_page.h), which the viewport
// scrolls with its content. A fixed box of the top layer is outside that content, as a fixed box is, and so is every
// box that its viewport holds (layoutRootScrolls).
LayoutNodeIndex topContainer(const LayoutTree* tree, LayoutNodeIndex node) {
    if (tree->pagination.box != nullptr)
        return kLayoutContainerViewport;
    if (layoutTreeNode(tree, node).parent != kPrLayoutNodeNone && layoutIsFixed(tree, node))
        return kLayoutContainerOutside;
    LayoutNodeIndex root = layoutNodeRoot(tree, node);
    if (layoutTreeNode(tree, root).topLayer && !layoutRootScrolls(tree, root))
        return kLayoutContainerOutside;
    return kLayoutContainerViewport;
}

// Returns the innermost sticky inline box that moves `node` with it, or kPrLayoutNodeNone. Placements pass over inline
// boxes, so these are found in the tree: the inline boxes between a node in flow and its block container, or the
// containing block of a box out of flow if that is an inline box.
LayoutNodeIndex stickyInlineAround(const LayoutTree* tree, LayoutNodeIndex node) {
    if (tree->styles->stickyGroups == 0)
        return kPrLayoutNodeNone;
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (n.kind != PrLayoutNodeKind_Text && layoutIsOutOfFlow(tree, node)) {
        LayoutNodeIndex containing = kPrLayoutNodeNone;
        layoutNodeHolder(tree, node, &containing);
        bool moves = containing != kPrLayoutNodeNone && layoutIsInlineBox(tree, containing) &&
            layoutNodeSticks(tree, containing);
        return moves ? containing : kPrLayoutNodeNone;
    }
    for (LayoutNodeIndex at = n.parent; at != kPrLayoutNodeNone && layoutIsInlineBox(tree, at);
            at = layoutTreeNode(tree, at).parent) {
        if (layoutNodeSticks(tree, at))
            return at;
    }
    return kPrLayoutNodeNone;
}

// Returns the container of the floats of the line-clamp container whose block formatting context holds `node`, placed
// in the box `parent`, if `node` is a float (kLayoutContainerFloats), or kPrLayoutNodeNone. The boxes between them are
// in flow in that context, and the float paints in its container's content. If one of them, or an inline box around the
// float, paints whole, it paints outside that content, and the float paints in no container of its floats: those boxes
// and their floats are left unclipped (layout_walk.h). What this reads of styles is an input of the containers' memos
// (layoutStyleChangesFloatsContainer). The box of `node` floats, as its fragment says.
PR_NOINLINE LayoutNodeIndex floatsContainerOfFloat(const LayoutTree* tree, LayoutNodeIndex node, LayoutNodeIndex parent) {
    for (LayoutNodeIndex at = layoutTreeNode(tree, node).parent; at != parent && at != kPrLayoutNodeNone &&
            layoutIsInlineBox(tree, at); at = layoutTreeNode(tree, at).parent) {
        if (layoutInlinePaintsWhole(tree->styles, layoutTreeNode(tree, at).style))
            return kPrLayoutNodeNone;
    }
    LayoutNodeIndex clips = kPrLayoutNodeNone;
    for (LayoutNodeIndex at = parent; at != kPrLayoutNodeNone; at = layoutCachePlacement(tree->cache, at).parent) {
        const LayoutTreeNode& n = layoutTreeNode(tree, at);
        if (!layoutKindIsElement(n.kind))
            return kPrLayoutNodeNone;
        if (establishesContext(tree, at)) {
            if (!clampsFloats(tree, at))
                return kPrLayoutNodeNone;
            return (clips != kPrLayoutNodeNone ? clips : at) | kLayoutContainerFloats;
        }
        if (layoutPaintsWholeAs(tree, at, n.style))
            return kPrLayoutNodeNone;
        if (clips == kPrLayoutNodeNone && layoutNodeClips(tree, at))
            clips = at;
    }
    return kPrLayoutNodeNone;
}

// Returns the container of the floats of the line-clamp container that `node`, placed in the box `parent` with the
// fragment `fragment`, paints in (floatsContainerOfFloat), or kPrLayoutNodeNone. Most trees have no line-clamp
// container, and most boxes do not float, which is told inline from what the caller has at hand.
inline LayoutNodeIndex floatsContainer(const LayoutTree* tree, LayoutNodeIndex node, LayoutNodeIndex parent,
        const LayoutFragment* PR_NULLABLE fragment) {
    if (tree->styles->clampGroups == 0 || fragment == nullptr || (fragment->flags & LayoutFragmentFlag_Float) == 0 ||
            parent == kPrLayoutNodeNone)
        return kPrLayoutNodeNone;
    return floatsContainerOfFloat(tree, node, parent);
}

// Returns the container that `node`, placed in the box `parent`, paints in if it does not stick itself, given the
// container `up` that `parent` paints in.
LayoutNodeIndex containerAround(const LayoutTree* tree, LayoutNodeIndex node, LayoutNodeIndex parent, LayoutNodeIndex up) {
    LayoutNodeIndex inlineBox = stickyInlineAround(tree, node);
    if (inlineBox != kPrLayoutNodeNone)
        return inlineBox | kLayoutContainerSticky;
    if (parent == kPrLayoutNodeNone)
        return topContainer(tree, node);
    LayoutNodeIndex floats = floatsContainer(tree, node, parent, layoutCachePlaced(tree->cache, node));
    if (floats != kPrLayoutNodeNone)
        return floats;
    return layoutNodeClips(tree, parent) ? parent : up;
}

// Returns the container, with its piece, of a box that `placement` places and that does not stick itself, given the
// container `up` that the content of the piece of the box's parent that holds it paints in. Returns the piece of the
// box of `floats`, the container of the floats of a line-clamp container (kLayoutContainerFloats), that holds the first
// piece of the float `node`.
uint32_t floatsPiece(const LayoutTree* tree, LayoutNodeIndex node, LayoutNodeIndex floats) {
    return layoutCachePieceWithin(tree->cache, LayoutPieceRef{node, 0}, layoutContainerBox(floats));
}

LayoutContainerAt containerAt(const LayoutTree* tree, LayoutNodeIndex node, LayoutPlacement placement, LayoutContainerAt up) {
    LayoutNodeIndex container = containerAround(tree, node, placement.parent, up.container);
    if (layoutContainerIsFloats(container))
        return LayoutContainerAt{container, floatsPiece(tree, node, container)};
    if (placement.parent != kPrLayoutNodeNone && container == placement.parent)
        return LayoutContainerAt{container, placement.piece};
    return LayoutContainerAt{container, container == up.container ? up.piece : 0};
}

LayoutContainerAt freshAt(const LayoutTree* tree, LayoutNodeIndex node);

// Returns the container that the content of the piece `piece` of the box `box` paints in, with its piece: the piece
// itself if the box clips, its sticky container if it sticks, and otherwise where the piece itself paints, along the
// boxes that hold its pieces. A box's first piece paints where its memo says, which `fresh` finds again from the
// placements without the memos.
LayoutContainerAt contentAt(const LayoutTree* tree, LayoutNodeIndex box, uint32_t piece, bool fresh) {
    const LayoutCache& cache = tree->cache;
    for (;;) {
        if (box == kPrLayoutNodeNone)
            return LayoutContainerAt{kLayoutContainerViewport, 0};
        if (layoutNodeClips(tree, box))
            return LayoutContainerAt{box, piece};
        if (layoutNodeSticks(tree, box))
            return LayoutContainerAt{box | kLayoutContainerSticky, piece};
        if (piece == 0) {
            // A memo that is not current is found again rather than read, which would reuse the storage of a read that
            // is filling the memos.
            bool current = box < cache.positioned.count && cache.positioned.data[box].version == cache.placed;
            if (fresh || !current)
                return freshAt(tree, box);
            const LayoutPositioned& memo = cache.positioned.data[box];
            return LayoutContainerAt{memo.container, memo.containerPiece};
        }
        LayoutPieceRef holder = layoutCacheHolder(cache, box, piece);
        box = holder.box;
        piece = holder.piece;
    }
}

// Returns the container of the box `node`, and its piece, as its memo holds them, found again from its placements
// without the memos.
LayoutContainerAt freshAt(const LayoutTree* tree, LayoutNodeIndex node) {
    if (layoutNodeSticks(tree, node))
        return LayoutContainerAt{node | kLayoutContainerSticky, 0};
    LayoutPlacement placement = layoutCachePlacement(tree->cache, node);
    LayoutContainerAt up{kLayoutContainerViewport, 0};
    if (placement.parent != kPrLayoutNodeNone)
        up = contentAt(tree, placement.parent, placement.piece, true);
    return containerAt(tree, node, placement, up);
}

// Returns the memo of the position and container of the box `node`. Recomputes the memos of the box and of its
// ancestors along its placements if they are stale. A read costs the number of boxes up to the nearest one with a
// current memo.
const LayoutPositioned& positioned(const LayoutTree* tree, LayoutNodeIndex node) {
    const LayoutCache& cache = tree->cache;
    auto current = [&](LayoutNodeIndex at) {
        return at < cache.positioned.count && cache.positioned.data[at].version == cache.placed;
    };
    if (current(node))
        return cache.positioned.data[node];
    if (cache.positioned.count < tree->nodes.count) {
        uint32_t from = cache.positioned.count;
        cache.positioned.resize(tree->nodes.count);
        for (uint32_t i = from; i < cache.positioned.count; ++i)
            cache.positioned.data[i] = LayoutPositioned{};
    }
    RawArray<LayoutNodeIndex>& path = cache.unpositioned;
    path.clear();
    for (LayoutNodeIndex at = node; at != kPrLayoutNodeNone && !current(at); at =
            layoutCachePlacement(cache, at).parent)
        path.push(at);
    // A tree with no sticky box finds each container from its placement alone.
    bool sticks = tree->styles->stickyGroups != 0;
    for (uint32_t i = path.count; i-- > 0;) {
        LayoutNodeIndex at = path.data[i];
        LayoutPlacement placement = layoutCachePlacement(cache, at);
        LayoutPositioned memo{.position = placement.offset, .version = cache.placed};
        LayoutContainerAt up{kLayoutContainerViewport, 0};
        if (placement.parent != kPrLayoutNodeNone) {
            const LayoutPositioned& above = cache.positioned.data[placement.parent];
            memo.position = above.position + placement.offset;
            // The content of the parent's first piece paints where the parent does, unless the parent clips.
            if (placement.piece == 0)
                up = LayoutContainerAt{above.container, above.containerPiece};
            else
                up = contentAt(tree, placement.parent, placement.piece, false);
        }
        LayoutNodeIndex floats = floatsContainer(tree, at, placement.parent, placement.fragment);
        LayoutContainerAt container;
        if (!sticks && placement.parent == kPrLayoutNodeNone)
            container = LayoutContainerAt{topContainer(tree, at), 0};
        else if (!sticks && floats != kPrLayoutNodeNone)
            container = LayoutContainerAt{floats, floatsPiece(tree, at, floats)};
        else if (!sticks && layoutNodeClips(tree, placement.parent))
            container = LayoutContainerAt{placement.parent, placement.piece};
        else if (!sticks)
            container = up;
        else if (layoutNodeSticks(tree, at))
            container = LayoutContainerAt{at | kLayoutContainerSticky, 0};
        else
            container = containerAt(tree, at, placement, up);
        memo.container = container.container;
        memo.containerPiece = container.piece;
        cache.positioned.data[at] = memo;
    }
    return cache.positioned.data[node];
}

// Returns the area that the box `fragment`, styled by `box`, adds to the overflow of its parent if it clips in an axis
// of `clips` (layoutPassedOverflow). Boxes that clip are rare, so this is kept out of layoutPassedOverflow, which a
// parent asks of each of its children.
PR_NOINLINE PrLayoutRect clippedPassedOverflow(const LayoutTree* tree, const LayoutFragment* fragment,
        const PrLayoutBoxStyle& box, LayoutClips clips) {
    return clippedArea(tree, fragment, box, clips, fragment->overflow);
}

// Returns the sides of the box fragment `fragment` that a break slices (layoutFragmentSliced).
LayoutSideFlags slicedSides(const LayoutTree* tree, const LayoutFragment* fragment) {
    if (fragment->kind != LayoutFragmentKind_Box || fragment->broken == 0)
        return 0;
    return layoutFragmentSliced(tree->styles, layoutTreeNode(tree, fragment->node).style, fragment);
}

} // namespace

PrLayoutRect layoutPassedOverflow(const LayoutTree* tree, const LayoutFragment* fragment) {
    switch (fragment->kind) {
        case LayoutFragmentKind_Line:
        case LayoutFragmentKind_Around: return fragment->overflow;
        case LayoutFragmentKind_Box: break;
        default: return layoutRectAt(kLayoutVecZero, fragment->extent);
    }
    if (fragment->node == kPrLayoutNodeNone)
        return fragment->overflow;
    const PrLayoutBoxStyle& box = layoutBoxStyle(tree->styles, layoutTreeNode(tree, fragment->node).style);
    LayoutClips clips = layoutClips(box);
    if (!clips.x && !clips.y)
        return fragment->overflow;
    return clippedPassedOverflow(tree, fragment, box, clips);
}

void layoutFragmentSetOverflow(const LayoutTree* tree, LayoutFragment* fragment) {
    fragment->overflow = childrenReach(tree, fragment, layoutRectAt(kLayoutVecZero, fragment->extent));
}

void layoutScrollerSetOverflow(const LayoutTree* tree, LayoutFragment* fragment, const PrLayoutBoxStyle& box,
        const PrLayoutUnit* padding, LayoutMode mode, PrLayoutRect flow) {
    PrLayoutRect port = layoutPaddingBox(tree, fragment, box);
    // The padding surrounds the in-flow content where layout placed it, whose end follows the margins of the boxes that
    // end it (css-overflow-3/#scrollable-overflow-calculation). A flex or grid container's in-flow content holds the
    // margin boxes of its items, before relative positioning moves them. A block container's holds the end of its flow
    // in the block axis, and the border boxes of its in-flow boxes and lines in the inline axis.
    auto padded = [](PrLayoutRect rect, const PrLayoutUnit* by) {
        return PrLayoutRect{
            rect.left - by[PrRectSide_Left], rect.top - by[PrRectSide_Top],
            rect.right + by[PrRectSide_Right], rect.bottom + by[PrRectSide_Bottom],
        };
    };
    PrLayoutRect bounds = padded(flow, padding);
    if (!layoutIsFlexContainer(box) && !layoutIsGridContainer(box)) {
        PrLayoutUnit inlinePadding[PrRectSide_Count] = {};
        const LayoutSide inlineSides[] = {LayoutSide_InlineStart, LayoutSide_InlineEnd};
        bool inlinePadded = false;
        for (LayoutSide side : inlineSides) {
            PrRectSide physical = layoutPhysicalSide(mode, side);
            inlinePadding[physical] = padding[physical];
            inlinePadded = inlinePadded || padding[physical] != kLayoutUnitZero;
        }
        // Without inline padding, the in-flow boxes add nothing that the children's reach does not.
        if (inlinePadded) {
            PrLayoutRect boxes = flow;
            bool any = true;
            addInFlowBounds(fragment, kLayoutVecZero, boxes, any);
            bounds = layoutRectUnion(bounds, padded(boxes, inlinePadding));
        }
    }
    fragment->overflow =
        cutAtOrigin(tree, fragment, box, layoutRectUnion(childrenReach(tree, fragment, port), bounds), port, mode);
}

PrLayoutScrollFlags layoutOverflowing(PrLayoutVec port, PrLayoutRect content) {
    PrLayoutScrollFlags axes = 0;
    if (port.x > kLayoutUnitZero && (content.left < kLayoutUnitZero || content.right > port.x))
        axes |= PrLayoutScrollFlag_X;
    if (port.y > kLayoutUnitZero && (content.top < kLayoutUnitZero || content.bottom > port.y))
        axes |= PrLayoutScrollFlag_Y;
    return axes;
}

PrLayoutScrollFlags layoutScrollbarsShown(const PrLayoutBoxStyle& box, PrLayoutScrollFlags overflowing) {
    if (box.scrollbarWidth == PrLayoutScrollbarWidth_None)
        return 0;
    auto shows = [](PrLayoutOverflow overflow, bool overflows) {
        if (overflow == PrLayoutOverflow_Scroll)
            return true;
        return (overflow == PrLayoutOverflow_Auto || overflow == PrLayoutOverflow_Visible) && overflows;
    };
    PrLayoutScrollFlags shown = 0;
    if (shows(box.overflowX, (overflowing & PrLayoutScrollFlag_X) != 0))
        shown |= PrLayoutScrollFlag_X;
    if (shows(box.overflowY, (overflowing & PrLayoutScrollFlag_Y) != 0))
        shown |= PrLayoutScrollFlag_Y;
    return shown;
}

LayoutSideFlags layoutGutterSides(const LayoutTree* tree, const PrLayoutBoxStyle& box, LayoutMode mode,
        PrLayoutScrollFlags shown) {
    if (layoutScrollbarRoom(tree, box) == kLayoutUnitZero)
        return 0;
    bool vertical = !layoutIsHorizontal(mode);
    LayoutSideFlags verticalSide = LayoutSideFlag_Right;
    if (!vertical && mode.direction == PrTextDirection_Rtl)
        verticalSide = LayoutSideFlag_Left;
    LayoutSideFlags sides = 0;
    if ((shown & PrLayoutScrollFlag_Y) != 0)
        sides |= verticalSide;
    if ((shown & PrLayoutScrollFlag_X) != 0)
        sides |= LayoutSideFlag_Bottom;
    // The gutter that the property controls is the one at an inline side, along the block axis.
    LayoutSideFlags inlineSide = vertical ? LayoutSideFlag_Bottom : verticalSide;
    PrLayoutOverflow blockOverflow = vertical ? box.overflowX : box.overflowY;
    if (box.scrollbarGutter != PrLayoutScrollbarGutter_Auto && blockOverflow != PrLayoutOverflow_Clip)
        sides |= inlineSide;
    if (box.scrollbarGutter == PrLayoutScrollbarGutter_StableBothEdges && (sides & inlineSide) != 0) {
        if (vertical)
            sides |= LayoutSideFlag_Top;
        else
            sides |= LayoutSideFlag_Left | LayoutSideFlag_Right;
    }
    return sides;
}

PrLayoutRect layoutGuttersInset(PrLayoutRect rect, LayoutSideFlags gutters, PrLayoutUnit room) {
    if ((gutters & LayoutSideFlag_Left) != 0)
        rect.left = rect.left + room;
    if ((gutters & LayoutSideFlag_Top) != 0)
        rect.top = rect.top + room;
    if ((gutters & LayoutSideFlag_Right) != 0)
        rect.right = rect.right - room;
    if ((gutters & LayoutSideFlag_Bottom) != 0)
        rect.bottom = rect.bottom - room;
    rect.right = layoutUnitMax(rect.left, rect.right);
    rect.bottom = layoutUnitMax(rect.top, rect.bottom);
    return rect;
}

PrLayoutRect layoutViewportPort(const LayoutTree* tree, const LayoutFragment* viewport) {
    PrLayoutRect rect = layoutRectAt(kLayoutVecZero, viewport->extent);
    LayoutSideFlags gutters = layoutFragmentGutters(viewport);
    if (gutters == 0 || tree->root == kPrLayoutNodeNone)
        return rect;
    const PrLayoutBoxStyle& root = layoutBoxStyle(tree->styles, layoutTreeNode(tree, tree->root).style);
    return layoutGuttersInset(rect, gutters, layoutScrollbarRoom(tree, root));
}

PrLayoutRect layoutPaddingBox(const LayoutTree* tree, const LayoutFragment* fragment, const PrLayoutBoxStyle& box) {
    LayoutSideFlags sliced = slicedSides(tree, fragment);
    auto border = [&](PrRectSide side) { return (sliced & (1u << side)) != 0 ? kLayoutUnitZero : box.border[side]; };
    PrLayoutRect rect{
        border(PrRectSide_Left), border(PrRectSide_Top),
        layoutUnitMax(border(PrRectSide_Left), fragment->extent.x - border(PrRectSide_Right)),
        layoutUnitMax(border(PrRectSide_Top), fragment->extent.y - border(PrRectSide_Bottom)),
    };
    LayoutSideFlags gutters = layoutFragmentGutters(fragment);
    return gutters != 0 ? layoutGuttersInset(rect, gutters, layoutScrollbarRoom(tree, box)) : rect;
}

PrLayoutRect layoutContentBox(const LayoutTree* tree, const LayoutFragment* fragment, const PrLayoutBoxStyle& box) {
    if (fragment->kind == LayoutFragmentKind_Replaced)
        return fragment->replaced.content;
    // Padding resolves on every side against the containing block's inline size (css-box-4/#padding-physical).
    PrLayoutRect content = layoutPaddingBox(tree, fragment, box);
    PrLayoutUnit base = kLayoutUnitZero;
    if (fragment->kind == LayoutFragmentKind_Box)
        base = layoutUnitMax(kLayoutUnitZero, fragment->box.containingInline);
    LayoutSideFlags sliced = slicedSides(tree, fragment);
    auto in = [&](PrRectSide side) {
        if ((sliced & (1u << side)) != 0)
            return kLayoutUnitZero;
        return layoutUnitMax(kLayoutUnitZero, layoutResolve(tree->styles, box.padding[side], base));
    };
    content.left += in(PrRectSide_Left);
    content.top += in(PrRectSide_Top);
    content.right = layoutUnitMax(content.left, content.right - in(PrRectSide_Right));
    content.bottom = layoutUnitMax(content.top, content.bottom - in(PrRectSide_Bottom));
    return content;
}

PrLayoutRect layoutOverflowClipEdge(const LayoutTree* tree, const LayoutFragment* fragment, const PrLayoutBoxStyle& box) {
    PrLayoutRect padding = layoutPaddingBox(tree, fragment, box);
    // The edges of the boxes, by PrLayoutVisualBox.
    const PrLayoutRect edges[] = {
        layoutRectAt(kLayoutVecZero, fragment->extent), padding, layoutContentBox(tree, fragment, box),
    };
    static_assert(PrLayoutVisualBox_BorderBox == 0 && PrLayoutVisualBox_PaddingBox == 1 &&
        PrLayoutVisualBox_ContentBox == 2, "edges are by PrLayoutVisualBox");
    // How far each side moves out from the edge of its box. A scroll container ignores an offset from its border box. A
    // replaced box clips as overflow: clip does, whatever its overflow (css-overflow-4/#overflow-control), though the
    // layout around it still treats it as a scroll container, as for a flex item's automatic minimum size.
    bool scrolls = fragment->kind != LayoutFragmentKind_Replaced && layoutIsScrollContainer(box);
    auto out = [&](PrRectSide side) {
        return scrolls && box.clipBox[side] == PrLayoutVisualBox_BorderBox ? kLayoutUnitZero : box.clipMargin[side];
    };
    PrLayoutRect edge{
        edges[box.clipBox[PrRectSide_Left]].left - out(PrRectSide_Left),
        edges[box.clipBox[PrRectSide_Top]].top - out(PrRectSide_Top),
        edges[box.clipBox[PrRectSide_Right]].right + out(PrRectSide_Right),
        edges[box.clipBox[PrRectSide_Bottom]].bottom + out(PrRectSide_Bottom),
    };
    return scrolls ? layoutRectIntersect(edge, padding) : edge;
}

PrLayoutRect layoutScrollingArea(const LayoutTree* tree, const LayoutFragment* fragment, const PrLayoutBoxStyle& box,
        LayoutMode mode) {
    PrLayoutRect port = layoutPaddingBox(tree, fragment, box);
    return layoutRectMoved(cutAtOrigin(tree, fragment, box, childrenReach(tree, fragment, port), port, mode),
        PrLayoutVec{-port.left, -port.top});
}

PrLayoutRect layoutScrollRange(PrLayoutVec portExtent, PrLayoutRect content) {
    return PrLayoutRect{
        layoutUnitMin(kLayoutUnitZero, content.left), layoutUnitMin(kLayoutUnitZero, content.top),
        layoutUnitMax(kLayoutUnitZero, content.right - portExtent.x),
        layoutUnitMax(kLayoutUnitZero, content.bottom - portExtent.y),
    };
}

PrLayoutVec layoutScrollClamp(PrLayoutVec offset, PrLayoutRect range) {
    return PrLayoutVec{
        layoutUnitMax(range.left, layoutUnitMin(offset.x, range.right)),
        layoutUnitMax(range.top, layoutUnitMin(offset.y, range.bottom)),
    };
}

PrLayoutRect layoutBoxScrollRange(const PrLayoutBoxStyle& box, PrLayoutVec portExtent, PrLayoutRect content) {
    PrLayoutRect range = layoutScrollRange(portExtent, content);
    if (box.overflowX == PrLayoutOverflow_Clip)
        range.left = range.right = kLayoutUnitZero;
    if (box.overflowY == PrLayoutOverflow_Clip)
        range.top = range.bottom = kLayoutUnitZero;
    return range;
}

PrLayoutScrollFlags layoutUserAxes(const PrLayoutBoxStyle& box) {
    PrLayoutScrollFlags axes = 0;
    if (box.overflowX == PrLayoutOverflow_Scroll || box.overflowX == PrLayoutOverflow_Auto)
        axes |= PrLayoutScrollFlag_X;
    if (box.overflowY == PrLayoutOverflow_Scroll || box.overflowY == PrLayoutOverflow_Auto)
        axes |= PrLayoutScrollFlag_Y;
    return axes;
}

PrLayoutScrollFlags layoutChainAxes(const PrLayoutBoxStyle& box) {
    auto chains = [](PrLayoutOverscroll overscroll) {
        return overscroll == PrLayoutOverscroll_Auto || overscroll == PrLayoutOverscroll_Chain;
    };
    // An axis that clips is not scrollable, and a scroll along it passes the container by
    // (css-overflow-3/#overflow-control).
    auto scrollable = [](PrLayoutOverflow overflow) {
        return overflow != PrLayoutOverflow_Clip && overflow != PrLayoutOverflow_Visible;
    };
    PrLayoutScrollFlags axes = 0;
    if (!scrollable(box.overflowX) || chains(box.overscrollX))
        axes |= PrLayoutScrollFlag_X;
    if (!scrollable(box.overflowY) || chains(box.overscrollY))
        axes |= PrLayoutScrollFlag_Y;
    return axes;
}

bool layoutIsInColumn(const LayoutTree* tree, LayoutNodeIndex node) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    PrLayoutDisplay parent = layoutBoxStyle(tree->styles, layoutTreeNode(tree, n.parent).style).display;
    if (parent == PrLayoutDisplay_TableColumn)
        return true;
    return parent == PrLayoutDisplay_TableColumnGroup && (!layoutKindIsElement(n.kind) ||
        layoutBoxStyle(tree->styles, n.style).display != PrLayoutDisplay_TableColumn);
}

PrLayoutUnit layoutExplicitInnerSize(const LayoutStyles* styles, const PrLayoutBoxStyle& box, bool horizontal) {
    PrLayoutLength size = horizontal ? box.containIntrinsicWidth : box.containIntrinsicHeight;
    if (layoutLengthIsFixed(size) && !layoutLengthReadsBase(size))
        return layoutUnitMax(kLayoutUnitZero, layoutResolve(styles, size, kLayoutUnitZero));
    return layoutUnit(-1);
}

PrLayoutUnit layoutContainedSize(const LayoutStyles* styles, const PrLayoutBoxStyle& box, bool horizontal) {
    return layoutUnitMax(kLayoutUnitZero, layoutExplicitInnerSize(styles, box, horizontal));
}

PrLayoutNaturalSize layoutNaturalSize(const LayoutTree* tree, LayoutNodeIndex node) {
    const PrLayoutBoxStyle& box = layoutBoxStyle(tree->styles, layoutTreeNode(tree, node).style);
    PrLayoutNaturalSize natural = layoutReplaced(tree, node).natural;
    if (!box.containInline && !box.containBlock)
        return natural;
    bool horizontal = layoutIsHorizontal(layoutOwnMode(tree, node));
    if (horizontal ? box.containInline : box.containBlock)
        natural.width = layoutContainedSize(tree->styles, box, true);
    if (horizontal ? box.containBlock : box.containInline)
        natural.height = layoutContainedSize(tree->styles, box, false);
    natural.ratio = 0;
    return natural;
}

double layoutNaturalRatio(const LayoutTree* tree, LayoutNodeIndex node) {
    const PrLayoutBoxStyle& box = layoutBoxStyle(tree->styles, layoutTreeNode(tree, node).style);
    if (box.containInline || box.containBlock)
        return 0;
    const PrLayoutNaturalSize& natural = layoutReplaced(tree, node).natural;
    if (natural.width.raw > 0 && natural.height.raw > 0)
        return double(natural.width.raw) / double(natural.height.raw);
    return natural.ratio > 0 ? double(natural.ratio) : 0;
}

bool layoutIsInlineLevel(const LayoutTree* tree, LayoutNodeIndex node) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (n.kind == PrLayoutNodeKind_Text || n.kind == PrLayoutNodeKind_LineBreak)
        return true;
    return prLayoutDisplayIsInlineLevel(layoutBoxStyle(tree->styles, n.style).display) && !layoutIsFloat(tree, node) &&
        !layoutIsOutOfFlow(tree, node) && !layoutInItemContainer(tree, node);
}

bool layoutIsAtomicInline(const LayoutTree* tree, LayoutNodeIndex node) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (n.kind == PrLayoutNodeKind_Text || n.kind == PrLayoutNodeKind_LineBreak || layoutIsFloat(tree, node) ||
            layoutIsOutOfFlow(tree, node))
        return false;
    // The check for a flex or grid container parent comes last, and runs only for the few boxes that would otherwise be
    // atomic.
    PrLayoutDisplay display = layoutBoxStyle(tree->styles, n.style).display;
    // The displays of atomic inline-level boxes, by PrLayoutDisplay.
    constexpr uint32_t kAtomic = 1u << PrLayoutDisplay_InlineBlock | 1u << PrLayoutDisplay_InlineFlex |
        1u << PrLayoutDisplay_InlineGrid | 1u << PrLayoutDisplay_InlineTable | 1u << PrLayoutDisplay_InlineMath;
    bool atomic = n.kind == PrLayoutNodeKind_Replaced || (kAtomic >> display & 1u) != 0 ||
        (display == PrLayoutDisplay_Inline && n.parent != kPrLayoutNodeNone &&
            layoutFontStyle(tree->styles, n.style).writingMode !=
            layoutFontStyle(tree->styles, layoutTreeNode(tree, n.parent).style).writingMode);
    return atomic && !layoutInItemContainer(tree, node);
}

bool layoutIsInlineBoxAs(const LayoutTree* tree, LayoutNodeIndex node, PrLayoutStyleIndex style) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (!layoutKindIsElement(n.kind) || n.parent == kPrLayoutNodeNone)
        return false;
    const PrLayoutBoxStyle& box = layoutBoxStyle(tree->styles, style);
    if (box.display != PrLayoutDisplay_Inline || box.floating != PrLayoutFloat_None ||
            layoutStyleTraits(tree->styles, style).positioned)
        return false;
    // An inline box whose writing mode differs from the writing mode of its parent is laid out as an inline-block.
    return layoutFontStyle(tree->styles, style).writingMode ==
        layoutFontStyle(tree->styles, layoutTreeNode(tree, n.parent).style).writingMode && !layoutInItemContainer(tree, node);
}

bool layoutContainmentAppliesAs(const LayoutTree* tree, LayoutNodeIndex node, PrLayoutStyleIndex style) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (!layoutKindIsBox(n.kind))
        return false;
    return layoutDisplayTakesContainment(layoutBoxStyle(tree->styles, style).display) &&
        !layoutIsInlineBoxAs(tree, node, style);
}

LayoutLineSides layoutLineSides(bool left, bool right, bool start, bool end, PrTextDirection direction) {
    bool ltr = direction == PrTextDirection_Ltr;
    return LayoutLineSides((left || (start && ltr) || (end && !ltr) ? LayoutLineSide_Left : 0) |
        (right || (end && ltr) || (start && !ltr) ? LayoutLineSide_Right : 0));
}

LayoutNodeIndex layoutOutOfFlowNoRun(const LayoutTree* tree, LayoutNodeIndex node) {
    LayoutNodeIndex last = node;
    for (uint32_t n = layoutTreeNode(tree, node).next; n != kPrLayoutNodeNone; n = layoutTreeNode(tree, n).next) {
        LayoutChildKind kind = layoutChildKind(tree, n);
        if (kind == LayoutChildKind_OutOfFlow)
            last = n;
        else if (kind != LayoutChildKind_None)
            return kind == LayoutChildKind_Inline ? kPrLayoutNodeNone : last;
    }
    return last;
}

LayoutNodeIndex layoutRunFirst(const LayoutTree* tree, LayoutNodeIndex node) {
    LayoutNodeIndex first = layoutIsRunContent(layoutTreeNode(tree, node)) ? node : kPrLayoutNodeNone;
    for (uint32_t p = layoutTreeNode(tree, node).previous; p != kPrLayoutNodeNone; p = layoutTreeNode(tree, p).previous) {
        if (layoutIsRunContent(layoutTreeNode(tree, p)))
            first = p;
        else if (layoutChildKind(tree, p) != LayoutChildKind_None)
            break;
    }
    return first;
}

LayoutNodeIndex layoutRunLast(const LayoutTree* tree, LayoutNodeIndex first) {
    LayoutNodeIndex last = first;
    for (uint32_t n = layoutTreeNode(tree, first).next; n != kPrLayoutNodeNone; n = layoutTreeNode(tree, n).next) {
        if (layoutIsRunContent(layoutTreeNode(tree, n)))
            last = n;
        else if (layoutChildKind(tree, n) != LayoutChildKind_None)
            break;
    }
    return last;
}

bool layoutRunIsBlank(const LayoutTree* tree, LayoutNodeIndex first, LayoutNodeIndex last) {
    for (uint32_t c = first;; c = layoutTreeNode(tree, c).next) {
        const LayoutTreeNode& n = layoutTreeNode(tree, c);
        if (n.kind == PrLayoutNodeKind_LineBreak && n.childKind != LayoutChildKind_None)
            return false;
        if (n.kind == PrLayoutNodeKind_Text) {
            // The document white space characters, which white-space affects (css-text-3/#white-space-processing).
            PrStringView text = layoutNodeText(tree, c);
            for (size_t i = 0; i < text.size; ++i) {
                char ch = text.data[i];
                if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r' && ch != '\f')
                    return false;
            }
        }
        if (c == last)
            return true;
    }
}

const PrLayoutBoxStyle& layoutAnonymousBoxStyle(void) {
    static const PrLayoutBoxStyle box = [] {
        PrLayoutBoxStyle b = prLayoutBoxStyleDefault();
        b.display = PrLayoutDisplay_Block;
        return b;
    }();
    return box;
}

const PrLayoutFlexStyle& layoutAnonymousFlexStyle(void) {
    static const PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    return flex;
}

const PrLayoutBoxStyle& layoutAnonymousCellStyle(void) {
    static const PrLayoutBoxStyle box = [] {
        PrLayoutBoxStyle b = prLayoutBoxStyleDefault();
        b.display = PrLayoutDisplay_TableCell;
        return b;
    }();
    return box;
}

const PrLayoutBoxStyle& layoutAnonymousTableStyle(void) {
    static const PrLayoutBoxStyle box = [] {
        PrLayoutBoxStyle b = prLayoutBoxStyleDefault();
        b.display = PrLayoutDisplay_Table;
        return b;
    }();
    return box;
}

bool layoutIsBlankText(const LayoutTree* tree, LayoutNodeIndex node) {
    if (layoutTreeNode(tree, node).kind != PrLayoutNodeKind_Text)
        return false;
    PrStringView text = layoutNodeText(tree, node);
    for (size_t i = 0; i < text.size; ++i) {
        char ch = text.data[i];
        if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r' && ch != '\f')
            return false;
    }
    return true;
}

LayoutNodeIndex layoutTablePartRunLast(const LayoutTree* tree, LayoutNodeIndex first, LayoutNodeIndex end) {
    LayoutNodeIndex last = first;
    for (uint32_t n = layoutTreeNode(tree, first).next; n != end; n = layoutTreeNode(tree, n).next) {
        LayoutChildKind kind = layoutChildKind(tree, n);
        if (kind == LayoutChildKind_TablePart)
            last = n;
        else if (kind != LayoutChildKind_None && !layoutIsBlankText(tree, n))
            break;
    }
    return last;
}

int32_t layoutStackLevelAs(const LayoutTree* tree, LayoutNodeIndex node, PrLayoutStyleIndex style) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (n.kind == PrLayoutNodeKind_Text || n.kind == PrLayoutNodeKind_LineBreak)
        return 0;
    const PrLayoutBoxStyle& box = layoutBoxStyle(tree->styles, style);
    if (!box.zIndexed || !layoutZIndexApplies(tree, node, box))
        return 0;
    return layoutEffectStyle(tree->styles, style).zIndex;
}

bool layoutIsStackingContextAs(const LayoutTree* tree, LayoutNodeIndex node, PrLayoutStyleIndex style) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (n.kind == PrLayoutNodeKind_Text || n.kind == PrLayoutNodeKind_LineBreak)
        return false;
    if (n.parent == kPrLayoutNodeNone)
        return true;
    if (!layoutStyleTraits(tree->styles, style).mayStack)
        return false;
    const PrLayoutBoxStyle& box = layoutBoxStyle(tree->styles, style);
    if (box.position == PrLayoutPosition_Fixed || box.position == PrLayoutPosition_Sticky || box.stacks ||
            box.display == PrLayoutDisplay_PageMargin || (box.zIndexed && layoutZIndexApplies(tree, node, box)))
        return true;
    const LayoutStyleTraits& traits = layoutStyleTraits(tree->styles, style);
    if (traits.composites)
        return true;
    // A transform and containment apply to a box other than an inline box, containment as its display decides
    // (layoutContainmentAppliesAs).
    if (!box.transformed && !traits.transforms && !layoutMayHaveContainmentEffects(box))
        return false;
    return !layoutIsInlineBoxAs(tree, node, style);
}

bool layoutPaintsWholeAs(const LayoutTree* tree, LayoutNodeIndex node, PrLayoutStyleIndex style) {
    // Most records' traits rule it out, and a walk asks this of every box.
    if (!layoutStyleTraits(tree->styles, style).mayPaintWhole)
        return false;
    const PrLayoutBoxStyle& box = layoutBoxStyle(tree->styles, style);
    return box.position != PrLayoutPosition_Static || box.transformed || box.stacks ||
        layoutOwnsLayer(tree->styles, style) || box.display == PrLayoutDisplay_PageMargin ||
        (box.zIndexed && layoutInItemContainer(tree, node)) ||
        (layoutMayHaveContainmentEffects(box) && layoutContainmentAppliesAs(tree, node, style));
}

bool layoutInlinePaintsWhole(const LayoutStyles* styles, PrLayoutStyleIndex style) {
    if (!layoutStyleTraits(styles, style).mayPaintWhole)
        return false;
    const PrLayoutBoxStyle& box = layoutBoxStyle(styles, style);
    return box.position != PrLayoutPosition_Static || box.stacks || layoutInlineOwnsLayer(styles, style);
}

bool layoutOwnsLayer(const LayoutStyles* styles, PrLayoutStyleIndex style) {
    const LayoutStyleTraits& traits = layoutStyleTraits(styles, style);
    return traits.composites || traits.transforms;
}

bool layoutInlineOwnsLayer(const LayoutStyles* styles, PrLayoutStyleIndex style) {
    return layoutStyleTraits(styles, style).composites;
}

bool layoutHasLayerAs(const LayoutTree* tree, LayoutNodeIndex node, PrLayoutStyleIndex style) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (!layoutKindIsBox(n.kind) || !layoutStyleTraits(tree->styles, style).mayPaintWhole)
        return false;
    if (layoutIsInlineBoxAs(tree, node, style))
        return layoutInlineOwnsLayer(tree->styles, style);
    return layoutOwnsLayer(tree->styles, style);
}

LayoutStyleTraits layoutStyleTraitsFromIndex(const LayoutStyles* styles, PrLayoutStyleIndex style) {
    const PrLayoutStyle& record = layoutStyle(styles, style);
    const PrLayoutBoxStyle& box = layoutTableAt(styles->box, record.groups[PrLayoutGroup_Box]);
    const PrLayoutEffectStyle& effects = layoutTableAt(styles->effects, record.groups[PrLayoutGroup_Effect]);
    bool positioned = layoutPositionIsOutOfFlow(box.position) && box.display != PrLayoutDisplay_None;
    // The properties that give the box a stacking context or a layer of its own, whatever its position. This is the
    // union of what layoutPaintsWholeAs and layoutInlinePaintsWhole read besides position. A z-index may apply to a
    // static box, such as a flex item. A record that names the default effects group, at index 0, has no transform.
    bool transforms = record.groups[PrLayoutGroup_Effect] != 0 && layoutHasTransform(effects);
    // Most records name the default compositing group, which makes no group.
    bool grouped = record.groups[PrLayoutGroup_Compositing] != 0 && layoutCompositingGroups(
        layoutTableAt(styles->compositing, record.groups[PrLayoutGroup_Compositing]));
    bool layered = effects.opacity < 1 || effects.layer || grouped || box.transformed || transforms;
    // A page-margin box makes a stacking context whatever its position (css-page-3/#painting).
    bool moved = box.position != PrLayoutPosition_Static || box.display == PrLayoutDisplay_PageMargin;
    const PrLayoutFlexStyle& flex = layoutTableAt(styles->flex, record.groups[PrLayoutGroup_Flex]);
    uint32_t justifySelf = flex.justifySelf & kPrLayoutAlignmentValueMask;
    const PrLayoutDecorationStyle& decoration =
        layoutTableAt(styles->decoration, record.groups[PrLayoutGroup_Decoration]);
    bool fixedBackground = false;
    bool textClip = decoration.backgroundClip == PrLayoutBackgroundClip_Text;
    bool localBackground = decoration.backgroundAttachment == PrLayoutBackgroundAttachment_Local;
    if (decoration.backgroundLayers != kPrLayoutBackgroundNone) {
        const LayoutBackground& layers = layoutBackgroundAt(&styles->backgrounds, decoration.backgroundLayers);
        for (uint32_t i = 0; i < layers.count; ++i) {
            fixedBackground = fixedBackground || layers.layers[i].attachment == PrLayoutBackgroundAttachment_Fixed;
            localBackground = localBackground || layers.layers[i].attachment == PrLayoutBackgroundAttachment_Local;
            textClip = textClip || layers.layers[i].clip == PrLayoutBackgroundClip_Text;
        }
    }
    LayoutChildren children =
        layoutChildrenFromBox(box, layoutTableAt(styles->math, record.groups[PrLayoutGroup_Math]).kind);
    // Only a block container has columns (css-multicol-1/#the-multi-column-model). The default table group, which most
    // records name, has none.
    bool multiColumn = false;
    if (record.groups[PrLayoutGroup_Table] != 0) {
        const PrLayoutFragmentationStyle& fragmentation =
            layoutTableAt(styles->table, record.groups[PrLayoutGroup_Table]).fragmentation;
        bool columns = fragmentation.columnCount != 0 || !layoutLengthIsAuto(fragmentation.columnWidth);
        bool blockContainer = children == LayoutChildren_Flow &&
            box.display != PrLayoutDisplay_Inline && box.display != PrLayoutDisplay_None &&
            box.display != PrLayoutDisplay_Marker && !prLayoutDisplayIsLayoutInternal(box.display);
        multiColumn = columns && (blockContainer || box.display == PrLayoutDisplay_TableCell ||
            box.display == PrLayoutDisplay_TableCaption);
    }
    bool vertical = layoutTableAt(styles->font, record.groups[PrLayoutGroup_Font]).writingMode !=
        PrLayoutWritingMode_HorizontalTb;
    bool contained = layoutMayHaveContainmentEffects(box);
    return LayoutStyleTraits{
        .childKind = layoutChildKindFromStyle(PrLayoutNodeKind_Element, &box, positioned),
        .vertical = vertical,
        .positioned = positioned,
        .mayPaintWhole = moved || layered || box.zIndexed || box.stacks || contained,
        .mayStack = box.position == PrLayoutPosition_Fixed || box.position == PrLayoutPosition_Sticky || box.zIndexed ||
            box.stacks || contained || layered || box.display == PrLayoutDisplay_PageMargin,
        .children = children,
        .justifies = justifySelf != PrLayoutAlignment_Auto && justifySelf != PrLayoutAlignment_Normal,
        .justifiesItems = (flex.justifyItems & kPrLayoutAlignmentValueMask) != PrLayoutAlignment_Normal,
        .composites = effects.opacity < 1 || effects.layer || grouped,
        .transforms = transforms,
        .fixedBackground = fixedBackground,
        .textClip = textClip,
        .scrolledBackground = textClip || localBackground,
        .outlined = decoration.outlineStyle != PrDrawBorderStyle_None && decoration.outlineWidth > kLayoutUnitZero,
        .wholeTablePart = (moved || layered || box.zIndexed || box.stacks || contained) &&
            (layoutDisplayIsRowGroup(box.display) ||
                box.display == PrLayoutDisplay_TableRow || box.display == PrLayoutDisplay_TableCell),
        .multiColumn = multiColumn,
        .establishesContext = layoutStyleEstablishesContext(box, multiColumn),
        .ellipsis = box.textOverflow == PrLayoutTextOverflow_Ellipsis && box.overflowX != PrLayoutOverflow_Visible && !vertical,
    };
}

bool layoutIsTransformed(const LayoutTree* tree, LayoutNodeIndex node) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (n.kind == PrLayoutNodeKind_Text || n.kind == PrLayoutNodeKind_LineBreak)
        return false;
    return layoutBoxStyle(tree->styles, n.style).transformed && !layoutIsInlineBox(tree, node);
}

bool layoutHoldsAll(const LayoutTree* tree, LayoutNodeIndex node) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (n.kind == PrLayoutNodeKind_Text || n.kind == PrLayoutNodeKind_LineBreak)
        return false;
    const PrLayoutBoxStyle& box = layoutBoxStyle(tree->styles, n.style);
    // A transform and containment do not apply to an inline box, and a filter does. A filtered document root holds
    // nothing: its fixed boxes stay the viewport's (filter-effects-1/#FilterProperty).
    if (box.filtered && !layoutIsDocumentRoot(tree, node))
        return true;
    // Containment applies to a box other than an inline box as its display decides (layoutContainmentAppliesAs).
    if (!box.transformed && !layoutMayHaveContainmentEffects(box))
        return false;
    return !layoutIsInlineBoxAs(tree, node, n.style);
}

LayoutNodeIndex layoutNodeHolder(const LayoutTree* tree, LayoutNodeIndex node, LayoutNodeIndex* PR_NULLABLE containing) {
    PrLayoutPosition position = layoutNodePositionScheme(tree, node);
    for (LayoutNodeIndex at = layoutTreeNode(tree, node).parent; at != kPrLayoutNodeNone; at =
            layoutTreeNode(tree, at).parent) {
        if (!layoutHoldsPosition(tree, at, position))
            continue;
        if (containing != nullptr)
            *containing = at;
        // The block container of a positioned inline box lays out the boxes it holds, once its lines are laid out.
        LayoutNodeIndex holder = at;
        while (layoutIsInlineBox(tree, holder))
            holder = layoutTreeNode(tree, holder).parent;
        return holder;
    }
    if (containing != nullptr)
        *containing = kPrLayoutNodeNone;
    return kPrLayoutNodeNone;
}

bool layoutFragmentStitched(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutRect border, PrLayoutRect* whole) {
    LayoutNodeIndex node = fragment->node;
    if (fragment->broken == 0 || fragment->kind != LayoutFragmentKind_Box || node == kPrLayoutNodeNone)
        return false;
    PrLayoutStyleIndex style = layoutTreeNode(tree, node).style;
    if (layoutFragmentSliced(tree->styles, style, fragment) == 0 || layoutIsTable(layoutBoxStyle(tree->styles, style)))
        return false;
    const LayoutFragment* first = layoutCachePlaced(tree->cache, node);
    uint32_t piece = layoutCacheSplitOf(tree->cache, node, fragment);
    if (first == nullptr || (piece == 0 && fragment != first))
        return false;
    LayoutMode mode = layoutOwnMode(tree, node);
    bool horizontal = layoutIsHorizontal(mode);
    auto extentOf = [&](const LayoutFragment* f) { return horizontal ? f->extent.y : f->extent.x; };
    if (extentOf(fragment) == kLayoutUnitZero)
        return false;
    PrLayoutUnit before = kLayoutUnitZero;
    PrLayoutUnit total = extentOf(first);
    if (piece > 0)
        before = total;
    Span<const LayoutSplit> splits = layoutCacheSplits(tree->cache, node);
    for (uint32_t i = 0; i < splits.count(); ++i) {
        PrLayoutUnit extent = extentOf(splits[i].fragment);
        if (i + 1 < piece)
            before = before + extent;
        total = total + extent;
    }
    *whole = border;
    switch (layoutPhysicalSide(mode, LayoutSide_BlockStart)) {
        case PrRectSide_Top:
            whole->top = border.top - before;
            whole->bottom = whole->top + total;
            break;
        case PrRectSide_Bottom:
            whole->bottom = border.bottom + before;
            whole->top = whole->bottom - total;
            break;
        case PrRectSide_Left:
            whole->left = border.left - before;
            whole->right = whole->left + total;
            break;
        default:
            whole->right = border.right + before;
            whole->left = whole->right - total;
            break;
    }
    return true;
}

bool layoutNodeClips(const LayoutTree* tree, LayoutNodeIndex node) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (!layoutKindIsElement(n.kind) || layoutIsDocumentRoot(tree, node))
        return false;
    const PrLayoutBoxStyle& box = layoutBoxStyle(tree->styles, n.style);
    LayoutClips clips = layoutClips(box);
    return clips.x || clips.y || box.clipped;
}

bool layoutNodeSticks(const LayoutTree* tree, LayoutNodeIndex node) {
    if (tree->styles->stickyGroups == 0)
        return false;
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (!layoutKindIsBox(n.kind) || n.parent == kPrLayoutNodeNone)
        return false;
    return layoutBoxStyle(tree->styles, n.style).position == PrLayoutPosition_Sticky;
}

LayoutContainerAt layoutStickyOuterContainer(const LayoutTree* tree, LayoutNodeIndex box, uint32_t piece) {
    if (piece != 0) {
        LayoutPieceRef holder = layoutCacheHolder(tree->cache, box, piece);
        if (holder.box != kPrLayoutNodeNone)
            positioned(tree, holder.box);
        return contentAt(tree, holder.box, holder.piece, false);
    }
    LayoutPlacement placement = layoutCachePlacement(tree->cache, box);
    LayoutContainerAt up{kLayoutContainerViewport, 0};
    if (placement.parent != kPrLayoutNodeNone) {
        positioned(tree, placement.parent);
        up = contentAt(tree, placement.parent, placement.piece, false);
    }
    return containerAt(tree, box, placement, up);
}

LayoutNodeIndex layoutStickyInlineAround(const LayoutTree* tree, LayoutNodeIndex node) {
    return stickyInlineAround(tree, node);
}

PrLayoutVec layoutNodePosition(const LayoutTree* tree, LayoutNodeIndex node) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (n.kind != PrLayoutNodeKind_Text && !layoutIsInlineBox(tree, node))
        return positioned(tree, node).position;
    LayoutNodeIndex parent = layoutCachePlacement(tree->cache, node).parent;
    return parent != kPrLayoutNodeNone ? positioned(tree, parent).position : kLayoutVecZero;
}

LayoutNodeIndex layoutFloatsClamp(const LayoutTree* tree, LayoutNodeIndex container) {
    LayoutNodeIndex clamp = layoutContainerBox(container);
    while (!establishesContext(tree, clamp))
        clamp = layoutCachePlacement(tree->cache, clamp).parent;
    return clamp;
}

PrLayoutRect layoutFloatsClip(const LayoutTree* tree, LayoutContainerAt at, PrLayoutVec offset) {
    const LayoutCache& cache = tree->cache;
    LayoutNodeIndex named = layoutContainerBox(at.container);
    LayoutNodeIndex clamp = layoutFloatsClamp(tree, at.container);
    uint32_t last = uint32_t(layoutCacheSplits(cache, clamp).count());
    if (layoutCachePieceWithin(cache, LayoutPieceRef{named, at.piece}, clamp) != last)
        return kLayoutClipNone;
    PrLayoutVec namedOffset = kLayoutVecZero;
    layoutCacheSplit(cache, named, at.piece, &namedOffset);
    PrLayoutVec clampOffset = kLayoutVecZero;
    const LayoutFragment* fragment = layoutCacheSplit(cache, clamp, last, &clampOffset);
    if (fragment == nullptr)
        return kLayoutClipNone;
    const PrLayoutBoxStyle& box = layoutBoxStyle(tree->styles, layoutTreeNode(tree, clamp).style);
    PrLayoutVec moved = offset + layoutNodePosition(tree, clamp) + clampOffset -
        (layoutNodePosition(tree, named) + namedOffset);
    PrLayoutRect content = layoutRectMoved(layoutContentBox(tree, fragment, box), moved);
    PrLayoutRect clip = kLayoutClipNone;
    switch (layoutPhysicalSide(layoutOwnMode(tree, clamp), LayoutSide_BlockEnd)) {
        case PrRectSide_Top: clip.top = content.top; break;
        case PrRectSide_Right: clip.right = content.right; break;
        case PrRectSide_Bottom: clip.bottom = content.bottom; break;
        case PrRectSide_Left: clip.left = content.left; break;
        default: break;
    }
    return clip;
}

bool layoutStyleChangesFloatsContainer(const LayoutTree* tree, LayoutNodeIndex node, PrLayoutStyleIndex was,
        PrLayoutStyleIndex style) {
    if (tree->styles->clampGroups == 0 || !layoutKindIsElement(layoutTreeNode(tree, node).kind))
        return false;
    const PrLayoutBoxStyle& before = layoutBoxStyle(tree->styles, was);
    const PrLayoutBoxStyle& after = layoutBoxStyle(tree->styles, style);
    if (before.continueMode != after.continueMode || before.floating != after.floating ||
            before.display != after.display || before.containLayout != after.containLayout ||
            before.containPaint != after.containPaint)
        return true;
    if (layoutStyleTraits(tree->styles, was).establishesContext !=
            layoutStyleTraits(tree->styles, style).establishesContext ||
            layoutFontStyle(tree->styles, was).writingMode != layoutFontStyle(tree->styles, style).writingMode)
        return true;
    if (layoutIsInlineBox(tree, node))
        return layoutInlinePaintsWhole(tree->styles, was) != layoutInlinePaintsWhole(tree->styles, style);
    return layoutPaintsWholeAs(tree, node, was) != layoutPaintsWholeAs(tree, node, style);
}

LayoutNodeIndex layoutNodeContainer(const LayoutTree* tree, LayoutNodeIndex node) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (n.kind != PrLayoutNodeKind_Text && !layoutIsInlineBox(tree, node))
        return positioned(tree, node).container;
    if (layoutNodeSticks(tree, node))
        return node | kLayoutContainerSticky;
    return layoutStickyOuterContainer(tree, node).container;
}

LayoutPositioned layoutNodePositioned(const LayoutTree* tree, LayoutNodeIndex node) {
    const LayoutTreeNode& n = layoutTreeNode(tree, node);
    if (n.kind != PrLayoutNodeKind_Text && !layoutIsInlineBox(tree, node))
        return positioned(tree, node);
    LayoutNodeIndex parent = layoutCachePlacement(tree->cache, node).parent;
    LayoutPositioned at{.position = kLayoutVecZero, .container = kLayoutContainerViewport};
    if (parent != kPrLayoutNodeNone)
        at = positioned(tree, parent);
    // An inline box or a text has a placement only in the first piece of its parent.
    LayoutNodeIndex container = node | kLayoutContainerSticky;
    if (!layoutNodeSticks(tree, node))
        container = containerAround(tree, node, parent, at.container);
    at.containerPiece = container == at.container ? at.containerPiece : 0;
    at.container = container;
    return at;
}

LayoutPositioned layoutBoxPositioned(const LayoutTree* tree, LayoutNodeIndex box) {
    return positioned(tree, box);
}

LayoutContainerAt layoutBoxContainerAt(const LayoutTree* tree, LayoutNodeIndex box, uint32_t piece) {
    const LayoutPositioned& memo = positioned(tree, box);
    if (piece == 0)
        return LayoutContainerAt{memo.container, memo.containerPiece};
    // Each piece of a sticky box paints in its own piece of the box's sticky container.
    if (memo.container == (box | kLayoutContainerSticky))
        return LayoutContainerAt{memo.container, piece};
    // Each piece of a float of a line-clamp container's context paints in the piece of the container of its floats that
    // holds it.
    if (layoutContainerIsFloats(memo.container))
        return LayoutContainerAt{
            memo.container,
            layoutCachePieceWithin(tree->cache, LayoutPieceRef{box, piece}, layoutContainerBox(memo.container)),
        };
    // A later piece paints where the content of the piece that holds it does, which may be in a box around the first
    // piece's container if a parallel flow carries the piece past it.
    LayoutPieceRef holder = layoutCacheHolder(tree->cache, box, piece);
    if (holder.box != kPrLayoutNodeNone)
        positioned(tree, holder.box);
    return contentAt(tree, holder.box, holder.piece, false);
}

LayoutNodeIndex layoutPositionsVerify(const LayoutTree* tree) {
    const LayoutCache& cache = tree->cache;
    for (LayoutNodeIndex node = 0; node < cache.positioned.count; ++node) {
        const LayoutPositioned& memo = cache.positioned.data[node];
        if (memo.version != cache.placed)
            continue;
        PrLayoutVec position = kLayoutVecZero;
        for (LayoutNodeIndex at = node; at != kPrLayoutNodeNone; at = layoutCachePlacement(cache, at).parent)
            position = position + layoutCachePlacement(cache, at).offset;
        if (position != memo.position ||
                !(freshAt(tree, node) == LayoutContainerAt{memo.container, memo.containerPiece}))
            return node;
    }
    return kPrLayoutNodeNone;
}

} // namespace pr_impl
