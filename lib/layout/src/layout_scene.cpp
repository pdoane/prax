// Scenes: a paint's recordings assembled into layers, each with its effects and the scroll containers it is in, and
// played into draw lists.

#include "layout/src/layout_scene.h"

#include "pr/alloc.h"
#include "pr/draw_commands.h"
#include "pr/draw_list.h"

#include "layout/src/layout_scrollbar.h"
#include "layout/src/layout_walk.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Assembling

// Returns the scene's container that `ref` names in the recording of the layer `layer`, whose containers start at
// `base` (LayoutPaintContainerRef), or kPaintScrollNone if it names none. A recording's own space is in the container
// that its layer is placed in, and a recording around it belongs to an ancestor layer. Returns the scene's scroll
// container of the box `node`, which the layer at `layer` or a layer around it holds, or kPaintScrollNone if none does.
uint32_t containerOf(const LayoutScene* scene, uint32_t layer, PrLayoutNode node) {
    for (uint32_t at = layer; at != kPaintScrollNone; at = scene->layers.data[at].parent) {
        const LayoutSceneLayer& l = scene->layers.data[at];
        for (uint32_t i = l.scrollStart; i < l.scrollStart + l.scrollCount; ++i) {
            const LayoutSceneContainer& c = scene->scrolls.data[i];
            if (c.node == node && c.kind == LayoutContainerKind_Scroll)
                return i;
        }
    }
    return kPaintScrollNone;
}

// Returns the scrollbars of `node`, the tree's root for the viewport's, as of the last layout, which the scene's
// container `container` scrolls.
LayoutSceneScrollbars scrollbarsOf(const LayoutTree* tree, LayoutNodeIndex node, uint32_t container) {
    const PrLayoutBoxStyle& box = layoutBoxStyle(tree->styles, layoutTreeNode(tree, node).style);
    const LayoutFragment* fragment = node == tree->root ? tree->fragment : layoutCachePlaced(tree->cache, node);
    LayoutMode mode = layoutOwnMode(tree, node);
    LayoutSceneScrollbars scrollbars{
        .node = node == tree->root ? kPrLayoutNodeNone : layoutNodeName(tree, node),
        .container = container,
        .room = layoutScrollbarRoom(tree, box),
        .left = layoutIsHorizontal(mode) && mode.direction == PrTextDirection_Rtl,
    };
    if (fragment != nullptr && fragment->kind == LayoutFragmentKind_Box) {
        scrollbars.gutters = fragment->box.gutters;
        scrollbars.shown = fragment->box.scrollbars;
    }
    prMemCopy(scrollbars.colors, layoutScrollStyle(tree->styles, layoutTreeNode(tree, node).style).scrollbarColors,
        sizeof(scrollbars.colors));
    return scrollbars;
}

// Returns `color` shaded by `amount`, from 0 to 1, toward black if it is light and toward white if it is dark, as a
// thumb under the pointer or held is.
PrColor16 shaded(PrColor16 color, float amount) {
    PrColor c = prColorFromColor16(color);
    float toward = 0.299f * c.r + 0.587f * c.g + 0.114f * c.b > 0.5f ? 0.0f : 1.0f;
    c.r += (toward - c.r) * amount;
    c.g += (toward - c.g) * amount;
    c.b += (toward - c.b) * amount;
    return prColor16FromColor(c);
}

// Draws `scrollbars` into `list` over the box's inner border edge `inner`, with the thumbs placed for the scroll offset
// `offset` of their container `container`, as `state` shows them (layoutScrollbarParts). A track that takes room fills
// it, with a line along each of its long edges, and the corner between two scrollbars takes the track's color. An
// overlay draws only its thumb, over its track and its inner edge's line while it shows wide. A thumb is a capsule, of
// a shade nearer the contrast of its color while the pointer is over it, and nearer still while it is held.
void drawScrollbars(PrDrawList* list, const LayoutSceneScrollbars& scrollbars, PrLayoutRect inner,
        const LayoutSceneContainer& container, PrLayoutScrollVec offset, const PrLayoutScrollbarState& state) {
    if (!(state.opacity > 0))
        return;
    const PrColor16* colors = scrollbars.colors;
    LayoutScrollbarShape shape{
        .inner = prLayoutRectToPx(inner),
        .room = prLayoutUnitToPx(scrollbars.room),
        .gutters = scrollbars.gutters,
        .shown = scrollbars.shown,
        .left = scrollbars.left,
        .wide = PrLayoutScrollFlags(state.hovered | state.pressed),
        .port = prLayoutVecToPx(container.portExtent),
        .range = prLayoutScrollRangeToPx(container.range),
        .offset = prLayoutScrollVecToPxFloat(offset),
    };
    LayoutScrollbarParts parts = layoutScrollbarParts(shape);
    bool overlay = shape.room <= 0;
    // Scrollbars wider than the box show only within it.
    prDrawListPushClipRect(list, shape.inner, PrDrawEdges_Snapped);
    bool grouped = state.opacity < 1;
    if (grouped) {
        PrDrawGroup group = prDrawGroupDefault();
        group.opacity = state.opacity;
        prDrawListPushGroup(list, &group);
    }
    for (uint32_t axis = 0; axis < 2; ++axis) {
        if (!parts.tracks[axis])
            continue;
        PrLayoutScrollFlags flag = axis == 0 ? PrLayoutScrollFlag_X : PrLayoutScrollFlag_Y;
        const PrRect& track = parts.track[axis];
        bool wide = (shape.wide & flag) != 0;
        if (!overlay || wide) {
            prDrawListRect(list, track, {.color = colors[PrLayoutScrollbarColor_Track]});
            PrRect innerLine = track;
            PrRect outerLine = track;
            if (axis == 1) {
                // The inner line faces the scrollport, and the outer runs down past the corner.
                float in = scrollbars.left ? track.right - 1 : track.left;
                float out = scrollbars.left ? track.left : track.right - 1;
                innerLine = PrRect{in, track.top, in + 1, track.bottom};
                outerLine = PrRect{out, track.top, out + 1, shape.inner.bottom};
            } else {
                innerLine = PrRect{track.left, track.top, track.right, track.top + 1};
                outerLine = PrRect{track.left, track.bottom - 1, track.right, track.bottom};
            }
            prDrawListRect(list, innerLine, {.color = colors[PrLayoutScrollbarColor_InnerEdge]});
            if (!overlay)
                prDrawListRect(list, outerLine, {.color = colors[PrLayoutScrollbarColor_OuterEdge]});
        }
        if (!parts.thumbs[axis])
            continue;
        PrColor16 color = colors[PrLayoutScrollbarColor_Thumb];
        if ((state.pressed & flag) != 0)
            color = shaded(color, 0.35f);
        else if ((state.thumbHovered & flag) != 0)
            color = shaded(color, 0.15f);
        const PrRect& t = parts.thumb[axis];
        float radius = parts.thickness[axis] / 2;
        PrVec2 a = axis == 1 ? PrVec2{t.left + radius, t.top + radius} : PrVec2{t.left + radius, t.top + radius};
        PrVec2 b = axis == 1 ? PrVec2{t.left + radius, t.bottom - radius} : PrVec2{t.right - radius, t.top + radius};
        prDrawListCapsule(list, a, b, radius, {.color = color});
    }
    if (parts.cornered)
        prDrawListRect(list, parts.corner, {.color = colors[PrLayoutScrollbarColor_Track]});
    if (grouped)
        prDrawListPopGroup(list);
    prDrawListPopClip(list);
}

uint32_t resolve(const LayoutTree* tree, const LayoutScene* scene, uint32_t layer, uint32_t base,
        LayoutPaintContainerRef ref) {
    switch (ref.kind) {
        case PaintRefKind_Own:
            return ref.value == kPaintScrollNone ? scene->layers.data[layer].placement : base + ref.value;
        case PaintRefKind_Container:
        case PaintRefKind_Space: {
            PrLayoutNode node = layoutNodeName(tree, layoutContainerBox(ref.value));
            // A box may name its sticky container, the container of its content and that of the floats it clips.
            bool sticky = ref.kind == PaintRefKind_Container && layoutContainerIsSticky(ref.value);
            bool floats = ref.kind == PaintRefKind_Container && layoutContainerIsFloats(ref.value);
            for (uint32_t at = scene->layers.data[layer].parent; at != kPaintScrollNone;
                    at = scene->layers.data[at].parent) {
                const LayoutSceneLayer& l = scene->layers.data[at];
                if (ref.kind == PaintRefKind_Space) {
                    if (l.node == node)
                        return l.placement;
                    continue;
                }
                for (uint32_t i = l.scrollStart; i < l.scrollStart + l.scrollCount; ++i) {
                    const LayoutSceneContainer& c = scene->scrolls.data[i];
                    if (c.node == node && c.piece == ref.piece && (c.kind == LayoutContainerKind_Sticky) == sticky &&
                            (c.kind == LayoutContainerKind_Floats) == floats)
                        return i;
                }
            }
            return kPaintScrollNone;
        }
        default: return kPaintScrollNone;
    }
}

// Returns true if `matrix` is the identity.
bool matrixIsIdentity(const PrMatrix4& matrix) {
    return prMemEquals(&matrix, &kLayoutTransformIdentity.matrix, sizeof(PrMatrix4));
}

// Returns the area that the box of `node` and what it holds may draw over, in the space of its layer: its overflow, its
// outline and its outer shadows, or for an inline box, its block container's.
PrRect inkOf(const LayoutTree* tree, LayoutNodeIndex node, const LayoutFragment* fragment) {
    PrLayoutRect ink = layoutRectUnion(layoutRectAt(kLayoutVecZero, fragment->extent), fragment->overflow);
    const PrLayoutDecorationStyle& decoration = layoutDecorationStyle(tree->styles, layoutTreeNode(tree, node).style);
    PrLayoutUnit outline = decoration.outlineWidth + decoration.outlineOffset;
    if (decoration.outlineStyle != PrDrawBorderStyle_None && outline > kLayoutUnitZero)
        ink = layoutRectUnion(ink, PrLayoutRect{
            kLayoutUnitZero - outline, kLayoutUnitZero - outline,
            fragment->extent.x + outline, fragment->extent.y + outline,
        });
    PrLayoutUnit reach = prLayoutUnitFromPxCeil(layoutShadowsReach(&tree->styles->effectLists, decoration.shadows));
    if (reach > kLayoutUnitZero)
        ink = layoutRectUnion(ink, PrLayoutRect{
            kLayoutUnitZero - reach, kLayoutUnitZero - reach, fragment->extent.x + reach, fragment->extent.y + reach,
        });
    return prLayoutRectToPx(ink);
}

// Returns true if a layer plays in a frame of its own, as a transformed layer does. The layer is transformed if
// `transformed` is set, and `fx` holds its resolved effects. In a frame, the effects resolve in the space of the
// layer's border box and apply within the containers that the layer is placed in. The root's layer plays in the
// viewport's content, whose fixed boxes stay in place as it scrolls. So the root's layer takes a frame only if an
// effect needs its border box's space. Its filter, blending and isolation apply as a group around its containers, as
// opacity does.
bool layerFramed(const LayoutSceneLayer& layer, const LayoutResolvedEffects* PR_NULLABLE fx, bool transformed) {
    if (transformed)
        return true;
    if (fx == nullptr)
        return false;
    bool spaced = fx->clipsRect || fx->clipsShape || fx->clipPath != nullptr || fx->coverage != nullptr ||
        fx->mask != nullptr || fx->backdrop != nullptr || fx->filterSpaced;
    return layer.parent != kPaintScrollNone || spaced;
}

// Adds the layer of a box with a layer of its own, at `offset` in its parent layer's space and in the scene's container
// `placement`, after `segmentsBefore` of its parent's segments. Then adds the layers that its chunk names.
void addLayer(LayoutTree* tree, LayoutScene* scene, LayoutNodeIndex node, const LayoutFragment* fragment,
        LayoutPieceAt opening, PrLayoutVec offset, bool root, uint32_t parent, uint32_t placement,
        uint32_t segmentsBefore, uint32_t order) {
    uint32_t index = scene->layers.count;
    LayoutSceneLayer& made = scene->layers.emplace();
    made = LayoutSceneLayer{};
    made.node = layoutNodeName(tree, node);
    made.parent = parent;
    made.segmentsBefore = segmentsBefore;
    made.order = order;
    made.placement = placement;
    made.offset = offset;
    made.extent = fragment->extent;
    bool visible = layoutColorStyle(tree->styles, layoutTreeNode(tree, node).style).visibility ==
        PrLayoutVisibility_Visible;
    made.hit = node == fragment->node && layoutHitFinds(tree, fragment, visible);
    // An inline box's layer is placed at its container, and no transform applies to it.
    const PrLayoutEffectStyle& effects = layoutEffectStyle(tree->styles, layoutTreeNode(tree, node).style);
    made.transform = kPaintScrollNone;
    if (node == fragment->node && (effects.layer || layoutHasTransform(effects))) {
        LayoutResolvedTransform transform = layoutNodeTransform(tree, node, fragment);
        // The container of a scrolling parent is in the recording of a layer around this one, which is already added.
        uint32_t scroll = kPaintScrollNone;
        if (transform.scroller != kPrLayoutNodeNone)
            scroll = layoutSceneNodeScroll(scene, layoutNodeName(tree, transform.scroller));
        made.transform = scene->transforms.count;
        scene->transforms.push(LayoutSceneTransform{
            .resolved = transform,
            .perspectiveScroll = scroll,
            .transformed = !matrixIsIdentity(transform.matrix),
        });
    }
    made.opacity = effects.opacity;
    made.effects = kPaintScrollNone;
    if (layoutStyle(tree->styles, layoutTreeNode(tree, node).style).groups[PrLayoutGroup_Compositing] != 0) {
        LayoutResolvedEffects resolved{};
        if (layoutEffectsResolve(tree, node, fragment, opening, inkOf(tree, node, fragment), &resolved)) {
            made.effects = scene->effects.count;
            scene->effects.push(resolved);
            // A layer that blends is isolated by the group of the layer it is in.
            bool blends = resolved.blendMode != PrDrawBlendMode_Normal ||
                resolved.composite != PrDrawComposite_SourceOver;
            if (blends && parent != kPaintScrollNone)
                scene->layers.data[parent].isolates = true;
        }
    }
    uint32_t at = layoutPaintChunk(tree, node, fragment, opening, root);
    // Chunks are looked up again by index, because adding the layers that a chunk names can add chunks.
    const LayoutPaintChunk* chunk = &tree->paint.chunks.data[at];
    // The scene's runs grow once for each chunk. A chunk can hold tens of thousands of segments, and a run that doubled
    // as they were pushed would copy them at each step and touch new pages that the scene does not keep.
    scene->scrolls.reserve(scene->scrolls.count + chunk->scrolls.count);
    scene->segments.reserve(scene->segments.count + chunk->segments.count);
    scene->slots.reserve(scene->slots.count + chunk->slots.count);
    scene->regions.reserve(scene->regions.count + chunk->regions.count);
    uint32_t base = scene->scrolls.count;
    for (uint32_t i = 0; i < chunk->scrolls.count; ++i) {
        const LayoutPaintScroll& s = chunk->scrolls.data[i];
        // What moves a sticky box is found anew for each scene, since it reads the layout of boxes around the recording
        // that holds the box.
        uint32_t sticky = kPaintScrollNone;
        LayoutSticky found{};
        if (s.kind == LayoutContainerKind_Sticky && layoutStickyFind(tree, layoutContainerBox(s.node), &found)) {
            sticky = scene->stickies.count;
            scene->stickies.push(found);
        }
        LayoutNodeIndex box = layoutContainerBox(s.node);
        LayoutSceneContainer scroll{
            .node = layoutNodeName(tree, box),
            .piece = s.piece,
            .parent = resolve(tree, scene, index, base, s.parent),
            .layer = index,
            .segment = s.segment,
            .order = s.order,
            .clip = s.clip,
            .range = prLayoutScrollRangeFromRect(s.range),
            .shown = s.range,
            .portExtent = s.portExtent,
            .userAxes = s.userAxes,
            .chainAxes = s.chainAxes,
            .kind = s.kind,
            .hit = s.hit,
            .sticky = sticky,
            .curved = s.curved,
            .box = kPaintScrollNone,
        };
        prMemCopy(scroll.corners, s.corners, sizeof(s.corners));
        const LayoutScrollWindow* window = s.kind == LayoutContainerKind_Scroll ? layoutScrollWindow(tree, box) : nullptr;
        if (window != nullptr) {
            const PrLayoutBoxStyle& style = layoutBoxStyle(tree->styles, layoutTreeNode(tree, box).style);
            scroll.range = layoutNodeScrollRange(tree, box, style, s.portExtent, s.range);
            scroll.base = window->base;
            scroll.windowed = window->axes;
        }
        if (s.box != kPaintScrollNone) {
            scroll.box = scene->boxes.count;
            scene->boxes.push(chunk->boxes.data[s.box]);
        }
        scene->scrolls.push(scroll);
    }
    LayoutSceneLayer& layer = scene->layers.data[index];
    layer.scrollStart = base;
    layer.scrollCount = chunk->scrolls.count;
    layer.segmentStart = scene->segments.count;
    layer.segmentCount = chunk->segments.count;
    uint32_t pinnedAt = 0;
    uint32_t outlinesAt = 0;
    for (uint32_t i = 0; i < chunk->segments.count; ++i) {
        const LayoutPaintSegment& segment = chunk->segments.data[i];
        prDrawListRetain(segment.list);
        uint32_t pinned = 0;
        if (pinnedAt < chunk->pinned.count && chunk->pinned.data[pinnedAt].segment == i) {
            const LayoutPaintPinning& held = chunk->pinned.data[pinnedAt++].pinning;
            if (held.mask != nullptr)
                prDrawListRetain(held.mask);
            scene->pinned.push(held);
            pinned = scene->pinned.count;
        }
        bool outlines = outlinesAt < chunk->outlines.count && chunk->outlines.data[outlinesAt] == i;
        if (outlines)
            ++outlinesAt;
        scene->segments.push(LayoutSceneSegment{
            .list = segment.list,
            .scroll = resolve(tree, scene, index, base, segment.scroll),
            .offset = segment.offset,
            .pinned = pinned,
            .outlines = outlines,
        });
    }
    layer.slotStart = scene->slots.count;
    layer.slotCount = chunk->slots.count;
    for (uint32_t i = 0; i < chunk->slots.count; ++i) {
        const LayoutPaintSlot& s = chunk->slots.data[i];
        uint32_t scrollbars = kPaintScrollNone;
        if (s.kind == LayoutSlotKind_Scrollbars) {
            scrollbars = scene->scrollbars.count;
            scene->scrollbars.push(scrollbarsOf(tree, s.node, containerOf(scene, index, layoutNodeName(tree, s.node))));
        }
        scene->slots.push(LayoutSceneSlot{
            s.embed, layoutNodeName(tree, s.node), index,
            resolve(tree, scene, index, base, s.scroll), s.segment, s.order, s.box, s.kind, s.color, scrollbars,
            s.clipped, s.hit, s.clip,
        });
    }
    layer.takenStart = scene->taken.count;
    layer.takenCount = chunk->taken.count;
    scene->taken.append(chunk->taken.span());
    layer.raisedStart = scene->raised.count;
    layer.raisedCount = chunk->raised.count;
    scene->raised.append(chunk->raised.span());
    layer.regionStart = scene->regions.count;
    layer.regionCount = chunk->regions.count;
    for (uint32_t i = 0; i < chunk->regions.count; ++i) {
        const LayoutPaintRegion& r = chunk->regions.data[i];
        scene->regions.push(LayoutSceneRegion{r.rect, resolve(tree, scene, index, base, r.scroll)});
    }
    for (uint32_t i = 0; i < tree->paint.chunks.data[at].layers.count; ++i) {
        const LayoutPaintChunk& named = tree->paint.chunks.data[at];
        LayoutPaintLayer l = named.layers.data[i];
        addLayer(tree, scene, l.node, l.fragment, l.opening, l.offset, false, index,
            resolve(tree, scene, index, base, l.scroll), l.segment, l.order);
    }
    scene->layers.data[index].end = scene->layers.count;
}

// ---------------------------------------------------------------------------------------------------------------------
// Frames

// What playing or searching a scene keeps for each layer it has reached: its frame and its origin in that frame. The
// frame is the nearest layer around it, or the layer itself, that a transform places, or kPaintScrollNone for the
// scene's space.
struct Frames {
    const LayoutScene* scene;
    RawArray<SceneLayerIndex> frame;   // by SceneLayerIndex
    RawArray<PrLayoutVec> origin;      // by SceneLayerIndex

    void reset() {
        frame.reset();
        origin.reset();
    }

    // Places the layer at `index` in its parent's frame, transformed if `transformed` is true. Returns its parent's
    // frame, and sets `at` to the top-left corner of its border box in that frame.
    uint32_t place(uint32_t index, bool transformed, PrLayoutVec* at) {
        if (frame.count < scene->layers.count) {
            frame.resize(scene->layers.count);
            origin.resize(scene->layers.count);
        }
        const LayoutSceneLayer& l = scene->layers.data[index];
        uint32_t outer = l.parent != kPaintScrollNone ? frame.data[l.parent] : kPaintScrollNone;
        *at = (l.parent != kPaintScrollNone ? origin.data[l.parent] : kLayoutVecZero) + l.offset;
        frame.data[index] = transformed ? index : outer;
        origin.data[index] = transformed ? kLayoutVecZero : *at;
        return outer;
    }

    // Returns true if the scene's container `scroll` is in the frame `in`: its layer is the frame's layer, or a layer
    // inside it.
    bool contains(uint32_t in, uint32_t scroll) const {
        uint32_t layer = scene->scrolls.data[scroll].layer;
        if (in == kPaintScrollNone)
            return true;
        return layer != kPaintScrollNone && layer >= in && layer < scene->layers.data[in].end;
    }

    // Returns the clip of the scene's container `scroll` in its frame.
    PrLayoutRect clipOf(uint32_t scroll) const {
        const LayoutSceneContainer& s = scene->scrolls.data[scroll];
        return s.layer != kPaintScrollNone ? layoutClipMoved(s.clip, origin.data[s.layer]) : s.clip;
    }

    // Returns true if the box of the scene's scroll container `scroll` in its frame holds `point`, within its corners'
    // curves.
    bool boxContains(uint32_t scroll, PrLayoutVec point) const {
        const LayoutSceneContainer& s = scene->scrolls.data[scroll];
        const LayoutPaintBox* own = s.box != kPaintScrollNone ? &scene->boxes.data[s.box] : nullptr;
        PrLayoutRect rect = own != nullptr ? own->rect : s.clip;
        PrLayoutRect box = s.layer != kPaintScrollNone ? layoutRectMoved(rect, origin.data[s.layer]) : rect;
        if (!layoutRectContains(box, point))
            return false;
        if (own == nullptr || !own->curved)
            return true;
        PrCornerRect shape{.rect = prLayoutRectToPx(box)};
        prMemCopy(shape.corners, own->corners, sizeof(shape.corners));
        return prCornerRectContains(shape, prLayoutVecToPx(point));
    }

    // Returns true if the clip of the scene's container `scroll` in its frame holds `point`, within its corners'
    // curves.
    bool clipContains(uint32_t scroll, PrLayoutVec point) const {
        PrLayoutRect clip = clipOf(scroll);
        if (!layoutRectContains(clip, point))
            return false;
        const LayoutSceneContainer& s = scene->scrolls.data[scroll];
        if (!s.curved)
            return true;
        PrCornerRect shape{.rect = prLayoutRectToPx(clip)};
        prMemCopy(shape.corners, s.corners, sizeof(s.corners));
        return prCornerRectContains(shape, PrVec2{prLayoutUnitToPx(point.x), prLayoutUnitToPx(point.y)});
    }
};

// The effects that a layer plays with: its own, or those that a player gives for its node.
struct LayerEffects {
    float opacity;
    const PrMatrix4* PR_NULLABLE transform;           // null for the identity
    const LayoutSceneTransform* PR_NULLABLE resolved; // the origin and perspective, set if `transform` is
};

LayerEffects layerEffects(const LayoutScene* scene, const LayoutSceneLayer& layer,
        const PrLayoutSceneEffect* PR_NULLABLE effects, uint32_t count) {
    LayerEffects out{.opacity = layer.opacity};
    const LayoutSceneTransform* t = layer.transform != kPaintScrollNone ? &scene->transforms.data[layer.transform] : nullptr;
    if (t != nullptr && t->transformed)
        out.transform = &t->resolved.matrix;
    for (uint32_t i = 0; i < count; ++i) {
        if (effects[i].node != layer.node)
            continue;
        if ((effects[i].flags & PrLayoutSceneEffectFlag_Opacity) != 0)
            out.opacity = effects[i].opacity;
        if ((effects[i].flags & PrLayoutSceneEffectFlag_Transform) != 0)
            out.transform = matrixIsIdentity(effects[i].transform) ? nullptr : &effects[i].transform;
    }
    if (t == nullptr)
        out.transform = nullptr;
    out.resolved = out.transform != nullptr ? t : nullptr;
    return out;
}

// The map of a transformed layer's plane into the plane it paints on, both with its border box's top left at the
// origin, and whether it hides the back that it shows.
struct LayerPlane {
    PrDMatrix4 map;
    PrDMatrix3 homography;
    bool hidden;
};

LayerPlane planeOf(const LayerEffects& e, const PrLayoutVec* offsets) {
    const LayoutSceneTransform& t = *e.resolved;
    PrLayoutVec scroll = t.perspectiveScroll != kPaintScrollNone ? offsets[t.perspectiveScroll] : kLayoutVecZero;
    PrDMatrix4 map = layoutPlaneMap(t.resolved, *e.transform, scroll);
    return LayerPlane{
        map, layoutPlaneHomography(map, kLayoutVecZero),
        t.resolved.backfaceHidden && prDMatrix4ShowsBack(&map),
    };
}

// The largest extent of a projected layer's plane, in pixels: the bounds of content that is unbounded, as the content
// of an unbounded operator is, are cut to it, since a projected group's bounds must be finite.
constexpr float kPlaneMaxExtent = 1 << 24;

// Returns true if the slot plays before the child layer, both named by one layer's recording.
bool slotFirst(const LayoutSceneSlot& slot, const LayoutSceneLayer& child) {
    return slot.segmentsBefore < child.segmentsBefore ||
        (slot.segmentsBefore == child.segmentsBefore && slot.order < child.order);
}

// ---------------------------------------------------------------------------------------------------------------------
// Playing

// Plays a scene into a list.
struct Player {
    const LayoutScene* scene;
    PrDrawList* list;
    const PrLayoutScenePlayOptions& options;
    const PrLayoutVec* offsets;         // by the scene's container
    const PrLayoutScrollVec* positions; // by the scene's container: a scroll container's offset, for its scrollbars
    Frames frames;

    // The containers whose clips and scroll offsets are pushed, outermost first. Consecutive pieces in the same
    // containers share them. `scope` is the index at which the containers pushed inside the innermost layer's effects
    // begin, and a piece inside those effects closes only these containers.
    RawArray<uint32_t> open;
    uint32_t scope;

    RawArray<uint32_t> chain;          // scratch: a piece's containers, innermost first

    void reset() {
        frames.reset();
        open.reset();
        chain.reset();
    }

    // Pushes the clip and scroll offset of the scene's container `scroll`. A sticky box clips nothing, and pushes only
    // its offset.
    void push(uint32_t scroll) {
        const LayoutSceneContainer& s = scene->scrolls.data[scroll];
        PrLayoutVec offset = offsets[scroll];
        open.push(scroll);
        if (s.kind == LayoutContainerKind_Sticky) {
            prDrawListPushTransformDAffine2(list, layoutTranslation(kLayoutVecZero - offset));
            return;
        }
        // The clip is placed at its corner, and the content is placed from there, so that neither carries the corner's
        // offset in its coordinates.
        PrLayoutRect clip = frames.clipOf(scroll);
        PrLayoutVec corner{clip.left, clip.top};
        prDrawListPushTransformDAffine2(list, layoutTranslation(corner));
        PrRect rect = prLayoutRectToPx(layoutRectMoved(clip, kLayoutVecZero - corner));
        if (s.curved) {
            PrCornerRect shape{.rect = rect};
            prMemCopy(shape.corners, s.corners, sizeof(s.corners));
            prDrawListPushClipCornerRect(list, shape, PrDrawEdges_Snapped);
        } else {
            prDrawListPushClipRect(list, rect, PrDrawEdges_Snapped);
        }
        prDrawListPushTransformDAffine2(list, layoutTranslation(kLayoutVecZero - corner - offset));
    }

    // Pops the open containers past the first `depth`.
    void closeTo(uint32_t depth) {
        for (; open.count > depth; --open.count) {
            prDrawListPopTransform(list);
            if (scene->scrolls.data[open.data[open.count - 1]].kind == LayoutContainerKind_Sticky)
                continue;
            prDrawListPopClip(list);
            prDrawListPopTransform(list);
        }
    }

    // Leaves the scene's container `scroll` open, along with the containers it is in, as far as the frame `frame` holds
    // them. Keeps the scope's containers that are among them, and pops and pushes the rest.
    void enter(uint32_t scroll, uint32_t frame) {
        chain.clear();
        for (uint32_t at = scroll; at != kPaintScrollNone && frames.contains(frame, at);
                at = scene->scrolls.data[at].parent)
            chain.push(at);
        uint32_t kept = scope;
        while (kept < open.count && kept - scope < chain.count && open.data[kept] == chain.data[chain.count - 1 - (kept - scope)])
            ++kept;
        closeTo(kept);
        for (uint32_t i = chain.count - (kept - scope); i-- > 0;)
            push(chain.data[i]);
    }

    // Begins the scope of a layer's effects, inside which the containers open around the effects stay open. Returns the
    // enclosing scope.
    uint32_t beginScope() {
        uint32_t outer = scope;
        scope = open.count;
        return outer;
    }
    void endScope(uint32_t outer) {
        closeTo(scope);
        scope = outer;
    }

    // Returns how far the open containers' scroll offsets move what is played in them.
    PrLayoutVec scrolled() const {
        PrLayoutVec total = kLayoutVecZero;
        for (uint32_t i = 0; i < open.count; ++i)
            total = total + offsets[open.data[i]];
        return total;
    }

    // Plays a segment of the layer at `layer`, in its container. A pinned segment is clipped and masked at the
    // segment's position. Its list is moved back by the scroll offsets that it ignores: every open container's offset
    // for a list pinned to the viewport, or its own container's offset for one pinned to the scrollport.
    void segment(uint32_t layer, const LayoutSceneSegment& segment) {
        enter(segment.scroll, frames.frame.data[layer]);
        PrLayoutVec at = frames.origin.data[layer] + segment.offset;
        if (segment.pinned == 0) {
            prDrawListEmbed(list, segment.list, layoutOffset(at));
            return;
        }
        const LayoutPaintPinning& pinned = scene->pinned.data[segment.pinned - 1];
        // The offset of the list from the segment. A list pinned to the scrollport is in its container's content, which
        // enter left open.
        PrLayoutVec moved = kLayoutVecZero;
        if (pinned.pin == LayoutPaintPin_Viewport) {
            moved = scrolled() - at;
        } else {
            PR_ASSERT(pinned.pin == LayoutPaintPin_Scrollport && open.count != 0 && open.last() == segment.scroll);
            moved = offsets[segment.scroll];
        }
        prDrawListPushClipRect(list, prLayoutRectToPx(layoutRectMoved(pinned.clip, at)), PrDrawEdges_Snapped);
        prDrawListPushTransformDAffine2(list, layoutTranslation(at));
        bool grouped = pinned.mask != nullptr || pinned.blendMode != PrDrawBlendMode_Normal ||
            pinned.composite != PrDrawComposite_SourceOver;
        PrDrawMask mask{};
        PrDrawGroup group = prDrawGroupDefault();
        if (grouped) {
            // The mask covers whole pixels, so that its texels align with pixels.
            PrRect box = prLayoutRectToPx(pinned.clip);
            PrRect area{prF32Floor(box.left), prF32Floor(box.top), prF32Ceil(box.right), prF32Ceil(box.bottom)};
            group.bounds = area;
            group.blendMode = pinned.blendMode;
            group.composite = pinned.composite;
            if (pinned.mask != nullptr) {
                mask = prDrawMaskFromList(pinned.mask, area, PrDrawMaskMode_Alpha, PrColorSpace_Srgb);
                group.mask = &mask;
            }
            prDrawListPushGroup(list, &group);
        }
        prDrawListEmbed(list, segment.list, layoutOffset(moved));
        if (grouped)
            prDrawListPopGroup(list);
        prDrawListPopTransform(list);
        prDrawListPopClip(list);
    }

    // Plays the root's background layers over the canvas, in the viewport's container.
    void canvas() {
        for (uint32_t i = 0; i < scene->canvasRuns.count; ++i) {
            const LayoutSceneCanvasRun& run = scene->canvasRuns.data[i];
            enter(0, kPaintScrollNone);
            prDrawListEmbed(list, run.list, layoutOffset(run.fixed ? scrolled() : kLayoutVecZero));
        }
    }

    // Returns how the scrollbars of `node` show (PrLayoutScenePlayOptions::scrollbars).
    PrLayoutScrollbarState scrollbarState(PrLayoutNode node) const {
        for (uint32_t i = 0; i < options.scrollbarCount; ++i) {
            if (options.scrollbars[i].node == node)
                return options.scrollbars[i];
        }
        return PrLayoutScrollbarState{.node = node, .opacity = options.scrollbarOpacity};
    }

    // Returns true if `slot` holds the scrollbars of an overlay, which play over all that their layer holds.
    bool overlays(const LayoutSceneSlot& slot) const {
        return slot.kind == LayoutSlotKind_Scrollbars &&
            scene->scrollbars.data[slot.scrollbars].room == kLayoutUnitZero;
    }

    // Plays the content of a slot in its container, clipped to its content box, with the box's top-left corner as the
    // origin.
    void slot(const LayoutSceneSlot& slot) {
        if (slot.kind == LayoutSlotKind_Scrollbars) {
            const LayoutSceneScrollbars& scrollbars = scene->scrollbars.data[slot.scrollbars];
            if (scrollbars.container == kPaintScrollNone)
                return;
            enter(slot.scroll, frames.frame.data[slot.layer]);
            PrLayoutRect inner = layoutRectMoved(slot.box, frames.origin.data[slot.layer]);
            // A box's clip rectangle clips its scrollbars too.
            bool clipped = slot.clipped;
            if (clipped)
                prDrawListPushClipRect(list,
                    prLayoutRectToPx(layoutRectMoved(slot.clip, frames.origin.data[slot.layer])), PrDrawEdges_Snapped);
            drawScrollbars(list, scrollbars, inner, scene->scrolls.data[scrollbars.container],
                positions[scrollbars.container], scrollbarState(scrollbars.node));
            if (clipped)
                prDrawListPopClip(list);
            return;
        }
        if (slot.kind == LayoutSlotKind_Caret) {
            if (scene->caretHidden)
                return;
            enter(slot.scroll, frames.frame.data[slot.layer]);
            PrLayoutRect bar = layoutRectMoved(slot.box, frames.origin.data[slot.layer]);
            prDrawListRect(list, prLayoutRectToPx(bar), {.color = slot.color});
            return;
        }
        if (options.embed == nullptr)
            return;
        enter(slot.scroll, frames.frame.data[slot.layer]);
        PrLayoutRect box = layoutRectMoved(slot.box, frames.origin.data[slot.layer]);
        PrLayoutVec extent{layoutRectWidth(box), layoutRectHeight(box)};
        prDrawListPushTransformDAffine2(list, layoutTranslation(PrLayoutVec{box.left, box.top}));
        prDrawListPushClipRect(list, prLayoutRectToPx(layoutRectAt(kLayoutVecZero, extent)), PrDrawEdges_Snapped);
        options.embed(options.embedContext, slot.embed, extent, list);
        prDrawListPopClip(list);
        prDrawListPopTransform(list);
    }

    // Plays the layer at `index` and its subtree: its effects around everything it holds, a transform placed by its own
    // container, and each segment, slot and child in its own container, at the point where its recording names it. A
    // transform that is not affine on the layer's plane plays the layer as a projected group, whose contents are
    // recorded into a list of their own first, so that the group's bounds are what they draw.
    void layer(uint32_t index) {
        const LayoutSceneLayer& l = scene->layers.data[index];
        const LayoutResolvedEffects* fx = l.effects != kPaintScrollNone ? &scene->effects.data[l.effects] : nullptr;
        // A layer that holds no recording, slot or layer plays nothing, and neither do its effects, except a filter,
        // which may draw from nothing, as a flood or an image does, and a backdrop filter, which draws what lies
        // beneath it.
        bool draws = fx != nullptr && (fx->filter != nullptr || fx->backdrop != nullptr);
        if ((l.segmentCount == 0 && l.slotCount == 0 && l.end == index + 1 && !draws) || (fx != nullptr && fx->hidden))
            return;
        LayerEffects e = layerEffects(scene, l, options.effects, options.effectCount);
        float opacity = e.opacity;
        // The root's layer does not isolate here: play wraps it in the page group, which isolates it together with the
        // root's background color.
        bool isolates = l.isolates && l.parent != kPaintScrollNone;
        bool transformed = e.transform != nullptr;
        LayerPlane plane{};
        PrDAffine2 affine{};
        bool projected = false;
        if (transformed) {
            plane = planeOf(e, offsets);
            if (plane.hidden)
                return;
            projected = !prDAffine2FromDMatrix3(&plane.homography, &affine);
        }
        bool framed = layerFramed(l, fx, transformed);
        PrLayoutVec at{};
        uint32_t outer = frames.place(index, framed, &at);
        bool grouped = (fx != nullptr || opacity < 1 || isolates) && !projected;
        // A framed layer is placed by its own containers, which stay open after it. Its pieces are in its own frame,
        // which no container open around it is in, and its group is inside its transform. A group of a layer without a
        // frame holds the containers of its layer's pieces.
        PrDrawList* around = list;
        if (framed) {
            enter(l.placement, outer);
            prDrawListPushTransformDAffine2(list, layoutTranslation(at));
            if (projected)
                list = prDrawListCreate();
            else if (transformed)
                prDrawListPushTransformSnapped(list, affine, PrDrawSnapFlag_Apart);
        } else if (grouped) {
            closeTo(scope);
        }
        if (grouped && fx == nullptr) {
            PrDrawGroup group = prDrawGroupDefault();
            group.opacity = opacity;
            group.isolated = isolates;
            prDrawListPushGroup(list, &group);
        }
        // A projected layer's opacity applies where its plane lands, outside its effects. Effects outside a frame
        // filter all that the containers around them show.
        LayoutEffectsPushed pushed{};
        if (fx != nullptr)
            pushed = layoutEffectsPush(*fx, projected ? 1 : opacity, isolates, list);
        bool scoped = framed || grouped;
        uint32_t outerScope = scoped ? beginScope() : scope;
        uint32_t played = 0;
        auto playTo = [&](uint32_t end) {
            for (; played < end && played < l.segmentCount; ++played)
                segment(index, scene->segments.data[l.segmentStart + played]);
        };
        uint32_t s = l.slotStart;
        uint32_t slotEnd = l.slotStart + l.slotCount;
        // An overlay's scrollbars play after everything else in the layer, over the content that they float above.
        bool overlaid = false;
        auto slotsTo = [&](const LayoutSceneLayer* PR_NULLABLE child) {
            for (; s < slotEnd && (child == nullptr || slotFirst(scene->slots.data[s], *child)); ++s) {
                playTo(scene->slots.data[s].segmentsBefore);
                if (overlays(scene->slots.data[s]))
                    overlaid = true;
                else
                    slot(scene->slots.data[s]);
            }
        };
        for (uint32_t child = index + 1; child < l.end; child = scene->layers.data[child].end) {
            slotsTo(&scene->layers.data[child]);
            playTo(scene->layers.data[child].segmentsBefore);
            layer(child);
        }
        slotsTo(nullptr);
        playTo(l.segmentCount);
        for (uint32_t i = l.slotStart; overlaid && i < slotEnd; ++i) {
            if (overlays(scene->slots.data[i]))
                slot(scene->slots.data[i]);
        }
        if (scoped)
            endScope(outerScope);
        if (fx != nullptr)
            layoutEffectsPop(pushed, list);
        else if (grouped)
            prDrawListPopGroup(list);
        if (projected) {
            PrDrawList* contents = list;
            list = around;
            prDrawListFreeze(contents);
            PrRect largest{-kPlaneMaxExtent, -kPlaneMaxExtent, kPlaneMaxExtent, kPlaneMaxExtent};
            PrRect bounds = prRectIntersect(prDrawListBounds(contents), largest);
            if (!prRectIsEmpty(bounds)) {
                PrMatrix4 projection = prMatrix4FromDMatrix4(&plane.map);
                PrDrawGroup group = prDrawGroupDefault();
                group.bounds = bounds;
                group.opacity = opacity;
                group.projection = &projection;
                prDrawListPushGroup(list, &group);
                prDrawListEmbed(list, contents, PrDVec2{0, 0});
                prDrawListPopGroup(list);
            }
            prDrawListRelease(contents);
            prDrawListPopTransform(list);
        } else if (transformed) {
            prDrawListPopTransform(list);
            prDrawListPopTransform(list);
        } else if (framed) {
            prDrawListPopTransform(list);
        }
    }
};

// ---------------------------------------------------------------------------------------------------------------------
// Scrolling

// Returns the container around `scroll` in the scene, across its layers, or kPaintScrollNone past the viewport.
uint32_t containerAround(const LayoutScene* scene, uint32_t scroll) {
    return scene->scrolls.data[scroll].parent;
}

// Returns the scroll container that is `scroll` or encloses it, skipping boxes that only clip.
uint32_t scrollerOf(const LayoutScene* scene, uint32_t scroll) {
    while (scroll != kPaintScrollNone && scene->scrolls.data[scroll].kind != LayoutContainerKind_Scroll)
        scroll = containerAround(scene, scroll);
    return scroll;
}

// Finds the container that a user's scroll at a point starts in, and whether the point is in the wheel region. The
// scroll starts in the container of the topmost piece of the scene at the point: a segment, within the bounds of what
// its list draws, the scrollport of a scroll container, or a slot. Each is tested through its own containers' clips, in
// painting order, so the last one found is the topmost. A scroll container whose box takes no pointer lets the point
// through to what lies beneath, with what it holds (css-ui-4/#pointer-events-control). A point that meets nothing is in
// the viewport's container, so a user's scroll there reaches the viewport.
struct ScrollFinder {
    const LayoutScene* scene;
    const PrLayoutSceneEffect* PR_NULLABLE effects;
    uint32_t count;
    const PrLayoutVec* offsets;     // by the scene's container
    uint32_t found;
    uint32_t slot;                  // the slot found, if the last found is one
    PrLayoutVec slotPoint;
    bool blocks;                    // a part of the wheel region holds the point
    bool covered;                   // positioned boxes from another container lie over what was found
    Frames frames;

    // Maps `point`, in the frame `frame`, into the content of the scene's container `scroll`, through the containers
    // that hold it and that the frame holds. Returns false if a clip excludes the point.
    bool enterChain(uint32_t scroll, uint32_t frame, PrLayoutVec* point) {
        if (scroll == kPaintScrollNone || !frames.contains(frame, scroll))
            return true;
        if (!enterChain(scene->scrolls.data[scroll].parent, frame, point) || !frames.clipContains(scroll, *point))
            return false;
        *point += offsets[scroll];
        return true;
    }

    // Notes that the point is in the scene's container `scroll`, or in none.
    void foundIn(uint32_t scroll) {
        found = scroll != kPaintScrollNone ? scroll : 0;
        slot = kPaintScrollNone;
        covered = false;
    }

    // Visits the layer at `index` with `point` in its parent's frame.
    void layer(uint32_t index, PrLayoutVec point) {
        const LayoutSceneLayer& l = scene->layers.data[index];
        LayerEffects e = layerEffects(scene, l, effects, count);
        bool transformed = e.transform != nullptr;
        LayerPlane plane{};
        if (transformed) {
            plane = planeOf(e, offsets);
            if (plane.hidden)
                return;
        }
        const LayoutResolvedEffects* fx = l.effects != kPaintScrollNone ? &scene->effects.data[l.effects] : nullptr;
        if (fx != nullptr && fx->hidden)
            return;
        bool framed = layerFramed(l, fx, transformed);
        PrLayoutVec at{};
        uint32_t outer = frames.place(index, framed, &at);
        uint32_t frame = frames.frame.data[index];
        if (transformed) {
            PrDMatrix3 inverse{};
            if (!enterChain(l.placement, outer, &point) || !prDMatrix3Invert(&plane.homography, &inverse) ||
                    !layoutVecProjected(inverse, point - at, &point))
                return;
        } else if (framed) {
            if (!enterChain(l.placement, outer, &point))
                return;
            point = point - at;
        }
        for (uint32_t r = l.regionStart; r < l.regionStart + l.regionCount && !blocks; ++r) {
            const LayoutSceneRegion& region = scene->regions.data[r];
            PrLayoutVec in = point;
            blocks = enterChain(region.scroll, frame, &in) &&
                layoutRectContains(layoutRectMoved(region.rect, frames.origin.data[index]), in);
        }
        // The layer's clip rectangle and clip path clip where it and what it holds are hit, as HitTester's clips do
        // (css-masking-1/#clipping-paths). A clip path that a source draws as coverage has no outline to test, and lets
        // the point through.
        if (fx != nullptr && (fx->clipsRect || fx->clipsShape || fx->clipPath != nullptr)) {
            PrLayoutVec own = point;
            if (!framed && !enterChain(l.placement, frame, &own))
                return;
            PrVec2 local = prLayoutVecToPx(own - frames.origin.data[index]);
            if (fx->clipsRect && !prRectContains(fx->clipRect, local))
                return;
            if (fx->clipsShape && !prCornerRectContains(fx->clipShape, local))
                return;
            if (fx->clipPath != nullptr && !prPathContains(fx->clipPath, local, fx->clipRule))
                return;
        }
        // The layer's own box lies beneath what it holds, and takes the point from what lies beneath it, as a hit test
        // finds the box whether or not it paints there.
        if (l.hit) {
            PrLayoutVec own = point;
            if (framed || enterChain(l.placement, frame, &own)) {
                PrLayoutVec local = own - frames.origin.data[index];
                if (layoutRectContains(layoutRectAt(kLayoutVecZero, l.extent), local))
                    foundIn(l.placement);
            }
        }
        // The layer's segments, scrollports, slots and children, in the order they play. A segment plays after the
        // names made before it, and a scrollport where its container opens, as a name does. A place is the number of
        // the layer's segments before it and its order among the names.
        struct Place {
            uint32_t segment;
            uint32_t order;
        };
        auto before = [](Place a, Place b) {
            return a.segment < b.segment || (a.segment == b.segment && a.order <= b.order);
        };
        uint32_t g = 0;
        uint32_t p = l.scrollStart;
        uint32_t portEnd = l.scrollStart + l.scrollCount;
        // Returns true if the scroll container `scroll` takes the pointer, and so do the scrollport and what it holds.
        auto takes = [&](uint32_t scroll) {
            return scroll == kPaintScrollNone || scene->scrolls.data[scroll].kind != LayoutContainerKind_Scroll ||
                scene->scrolls.data[scroll].hit;
        };
        // Moves to the layer's next scrollport that takes the pointer, and returns true if there is one.
        auto port = [&]() {
            while (p < portEnd && (scene->scrolls.data[p].kind != LayoutContainerKind_Scroll || !takes(p)))
                ++p;
            return p < portEnd;
        };
        uint32_t s = l.slotStart;
        uint32_t slotEnd = l.slotStart + l.slotCount;
        uint32_t t = l.takenStart;
        uint32_t takenEnd = l.takenStart + l.takenCount;
        uint32_t r = l.raisedStart;
        uint32_t raisedEnd = l.raisedStart + l.raisedCount;
        auto piecesTo = [&](const LayoutSceneLayer* PR_NULLABLE child) {
            Place until = child != nullptr ? Place{child->segmentsBefore, child->order} : Place{UINT32_MAX, UINT32_MAX};
            for (;;) {
                // The next piece is the first to play of the next segment, scrollport and slot, if it plays before the
                // child.
                Place segmentAt{g, UINT32_MAX};
                bool segmentNext = g < l.segmentCount && (child == nullptr || before(segmentAt, until));
                bool portNext = port();
                Place portAt = portNext ? Place{scene->scrolls.data[p].segment, scene->scrolls.data[p].order} : Place{};
                portNext = portNext && (child == nullptr || before(portAt, until));
                bool slotNext = s < slotEnd && (child == nullptr || slotFirst(scene->slots.data[s], *child));
                Place slotAt{};
                if (slotNext)
                    slotAt = Place{scene->slots.data[s].segmentsBefore, scene->slots.data[s].order};
                // A user's scroll over the container's border box starts with it, over its scrollbars as over its
                // scrollport.
                if (portNext && (!segmentNext || before(portAt, segmentAt)) && (!slotNext || before(portAt, slotAt))) {
                    PrLayoutVec in = point;
                    if (enterChain(scene->scrolls.data[p].parent, frame, &in) && frames.boxContains(p, in))
                        foundIn(p);
                    ++p;
                    continue;
                }
                if (segmentNext && (!slotNext || !before(slotAt, segmentAt))) {
                    const LayoutSceneSegment& segment = scene->segments.data[l.segmentStart + g++];
                    // A pinned segment paints a background, which the box's other segments also hold. An outline does
                    // not take the pointer.
                    if (segment.pinned != 0 || segment.outlines)
                        continue;
                    while (t < takenEnd && scene->taken.data[t].segment < g - 1)
                        ++t;
                    bool taken = t < takenEnd && scene->taken.data[t].segment == g - 1;
                    // What a scroll container that does not take the pointer holds takes it only over the boxes in it
                    // that take it themselves (LayoutPaintRecording::taken).
                    bool own = takes(segment.scroll);
                    if (!own && !taken)
                        continue;
                    PrLayoutVec in = point;
                    if (!enterChain(segment.scroll, frame, &in))
                        continue;
                    PrLayoutVec local = in - frames.origin.data[index] - segment.offset;
                    // Positioned boxes of another container over a scroll container or slot found beneath them may take
                    // the point.
                    while (r < raisedEnd && scene->raised.data[r].segment < g - 1)
                        ++r;
                    uint32_t container = segment.scroll != kPaintScrollNone ? segment.scroll : 0;
                    if (r < raisedEnd && scene->raised.data[r].segment == g - 1 &&
                            (slot != kPaintScrollNone || found != container) &&
                            layoutRectContains(scene->raised.data[r].rect, local))
                        covered = true;
                    bool holds = false;
                    if (own)
                        holds = prRectContains(prDrawListBounds(segment.list), prLayoutVecToPx(local));
                    else
                        holds = layoutRectContains(scene->taken.data[t].rect, local);
                    if (holds)
                        foundIn(segment.scroll);
                    continue;
                }
                if (!slotNext)
                    return;
                const LayoutSceneSlot& candidate = scene->slots.data[s++];
                // Embedded content whose element does not take the pointer lets the point through to what lies beneath
                // it.
                if (candidate.kind != LayoutSlotKind_Embed || !candidate.hit)
                    continue;
                PrLayoutVec in = point;
                PrLayoutRect box = layoutRectMoved(candidate.box, frames.origin.data[index]);
                if (!enterChain(candidate.scroll, frame, &in) || !layoutRectContains(box, in))
                    continue;
                foundIn(candidate.scroll);
                slot = s - 1;
                slotPoint = in - PrLayoutVec{box.left, box.top};
            }
        };
        for (uint32_t child = index + 1; child < l.end; child = scene->layers.data[child].end) {
            piecesTo(&scene->layers.data[child]);
            layer(child, point);
        }
        piecesTo(nullptr);
    }
};

// Returns `top` over `bottom`, source-over on encoded values as a target blends, both straight alpha.
PrColor colorOver(PrColor top, PrColor bottom) {
    float alpha = top.a + bottom.a * (1 - top.a);
    if (alpha <= 0)
        return PrColor{0, 0, 0, 0};
    auto over = [&](float a, float b) { return (a * top.a + b * bottom.a * (1 - top.a)) / alpha; };
    return PrColor{over(top.r, bottom.r), over(top.g, bottom.g), over(top.b, bottom.b), alpha};
}

// Returns true if something blends in the root's layer. The layer then plays in the page group together with the root's
// background color, separate from the canvas color that the host set (compositing-1/#pagebackdrop).
bool pageGrouped(const LayoutScene* scene) {
    return scene->layers.count != 0 && scene->layers.data[0].isolates;
}

// Returns the color that fills the canvas beneath the root's layer: the host's canvas color, with the root's background
// color over it unless the page group draws that color.
PrColor fillColor(const LayoutScene* scene) {
    return pageGrouped(scene) ? scene->hostCanvasColor : colorOver(scene->rootBackground, scene->hostCanvasColor);
}

// Adds to `runs` the root's background layers drawn over `canvas`, from the bottom up, positioned in the root's boxes,
// with its border box at `border` (css-backgrounds-3/#root-background). A layer fixed to the viewport is a run of its
// own, positioned in and painting the viewport of `viewport`, in the viewport's space. Adds nothing for layers that
// draw nothing. A background whose layers blend is one run: an isolated group of the root's background color and its
// layers (compositing-1/#background-blend-mode), in which a fixed layer is placed as if it scrolled.
void canvasLayers(LayoutTree* tree, const LayoutFragment* root, PrLayoutRect border, PrLayoutRect canvas,
        PrLayoutVec viewport, RawArray<LayoutSceneCanvasRun>& runs) {
    PrLayoutStyleIndex style = layoutTreeNode(tree, root->node).style;
    const PrLayoutDecorationStyle& decoration = layoutDecorationStyle(tree->styles, style);
    const LayoutBackground& layers = layoutBackgroundAt(&tree->styles->backgrounds, decoration.backgroundLayers);
    LayoutBackgroundBoxes boxes = layoutBackgroundBoxes(tree->styles, root,
        layoutFragmentSliced(tree->styles, style, root), layoutBoxStyle(tree->styles, style), prLayoutRectToPx(border));
    boxes.area = prLayoutRectToPx(canvas);
    if (layers.blends) {
        PrDrawList* list = prDrawListCreate();
        PrDrawGroup group = prDrawGroupDefault();
        group.isolated = true;
        group.bounds = boxes.area;
        prDrawListPushGroup(list, &group);
        prDrawListRect(list, boxes.area, {.color = decoration.background, .edges = PrDrawEdges_Snapped});
        for (uint32_t i = layers.count; i-- > 0;)
            layoutBackgroundPaintLayer(tree->textures, &tree->styles->compounds, layers.layers[i], boxes, list);
        prDrawListPopGroup(list);
        prDrawListFreeze(list);
        runs.push(LayoutSceneCanvasRun{list, false});
        return;
    }
    PrRect port{0, 0, prLayoutUnitToPx(viewport.x), prLayoutUnitToPx(viewport.y)};
    LayoutBackgroundBoxes fixedBoxes{.boxes = {port, port, port}, .area = port};
    // A layer fixed to the viewport needs a run of its own, because the run is played at another offset. A layer that
    // draws nothing gets no run.
    bool open = false;
    for (uint32_t i = layers.count; i-- > 0;) {
        const PrLayoutBackgroundLayer& layer = layers.layers[i];
        bool fixed = layer.attachment == PrLayoutBackgroundAttachment_Fixed;
        if (!open || fixed || runs.last().fixed) {
            runs.push(LayoutSceneCanvasRun{prDrawListCreate(), fixed});
            open = false;
        }
        bool drew = layoutBackgroundPaintLayer(tree->textures, &tree->styles->compounds, layer, fixed ? fixedBoxes : boxes,
            runs.last().list);
        if (!drew && !open) {
            prDrawListRelease(runs.last().list);
            runs.pop();
            continue;
        }
        open = true;
    }
    for (uint32_t i = 0; i < runs.count; ++i)
        prDrawListFreeze(runs.data[i].list);
}

// Draws a root other than the viewport's into a new list: its layers in place, with their own effects, and its scroll
// containers at the tree's offsets. Its own containing block does not scroll.
PrDrawList* drawRoot(LayoutTree* tree, const LayoutLaidRoot& root, const PrLayoutScene** out) {
    PrLayoutScene* scene = allocZeroed<PrLayoutScene>();
    scene->viewportScrollbars = kPaintScrollNone;
    scene->references.storeRelaxed(1);
    scene->caretHidden = tree->carets.hidden;
    const LayoutFragment* viewport = root.fragment;
    const LayoutChild& top = viewport->children[0];
    // What the root draws outside its containing block is the painter's to clip.
    PrLayoutUnit far = kLayoutClipUnbounded;
    PrLayoutRect unbounded{PrLayoutUnit{-far.raw}, PrLayoutUnit{-far.raw}, far, far};
    scene->scrolls.push(LayoutSceneContainer{
        .node = kPrLayoutNodeNone,
        .parent = kPaintScrollNone,
        .layer = kPaintScrollNone,
        .clip = unbounded,
        .portExtent = viewport->extent,
        .kind = LayoutContainerKind_Clip,
        .sticky = kPaintScrollNone,
        .box = kPaintScrollNone,
    });
    addLayer(tree, scene, top.fragment->node, top.fragment,
        LayoutPieceAt{kLayoutPieceNone, kLayoutPieceNone, kLayoutPieceNone}, top.offset, false, kPaintScrollNone, 0, 0, 0);
    RawArray<PrLayoutSceneScroll> scrolls;
    scrolls.resize(prLayoutSceneScrolls(static_cast<const PrLayoutTree*>(tree), scene, nullptr, 0));
    prLayoutSceneScrolls(static_cast<const PrLayoutTree*>(tree), scene, scrolls.data, scrolls.count);
    PrLayoutScenePlayOptions options = prLayoutScenePlayOptionsDefault();
    options.scrolls = scrolls.data;
    options.scrollCount = scrolls.count;
    PrDrawList* list = prDrawListCreate();
    layoutScenePlay(scene, list, options);
    prDrawListFreeze(list);
    scrolls.reset();
    *out = scene;
    return list;
}

// Draws the roots other than the viewport's that need drawing again, last first, so that a root's drawing is ready
// before the painters that may draw it. A root needs drawing again if it has no drawing, if this paint recorded any of
// its layers again, or if a layout, a layer's effects or a window of a longer content changed since the last paint. The
// replaced nodes whose painters drew a root that is drawn again draw it again in this paint.
void drawRoots(LayoutTree* tree) {
    LayoutInputFlags reads = LayoutInputFlag_Layout | LayoutInputFlag_Effects | LayoutInputFlag_Scrolls;
    bool stale = (tree->paintedFor & reads) != 0;
    for (uint32_t i = tree->roots.count; i-- > 0;) {
        LayoutLaidRoot& root = tree->roots.data[i];
        if (root.fragment == nullptr || root.fragment->childCount == 0)
            continue;
        uint32_t recorded = tree->stats.layersRecorded;
        const PrLayoutScene* scene = nullptr;
        PrDrawList* list = drawRoot(tree, root, &scene);
        if (!stale && root.drawing != nullptr && tree->stats.layersRecorded == recorded) {
            prDrawListRelease(list);
            prLayoutSceneRelease(scene);
            continue;
        }
        prDrawListRelease(root.drawing);
        prLayoutSceneRelease(root.scene);
        root.drawing = list;
        root.scene = scene;
        root.revision = ++tree->rootDrawings;
        for (uint32_t k = 0; k < tree->rootReaders.count; ++k) {
            if (tree->rootReaders.data[k].root == root.node)
                layoutTreeRepaintContent(tree, tree->rootReaders.data[k].replaced, tree->paint.paints - 1);
        }
    }
}

} // namespace

bool layoutSceneIsCurrent(const LayoutTree* tree) {
    // Nothing a scene reads changed since the last one: its layout, its recordings and its effects, and the top layer
    // that it shows, which a layout may change while the root keeps its fragment.
    if (tree->scene == nullptr || tree->pendingPaint != 0 || tree->sceneFragment != tree->fragment ||
            tree->sceneTopLayer.count != tree->topLayer.count)
        return false;
    for (uint32_t i = 0; i < tree->topLayer.count; ++i) {
        if (tree->sceneTopLayer.data[i] != tree->topLayer.data[i].fragment)
            return false;
    }
    return true;
}

const PrLayoutScene* layoutScene(LayoutTree* tree) {
    // The recordings are kept while they wait for a texture, and made again once one arrives or the cache moves to
    // another device.
    if (layoutTexturesRefresh(tree->textures))
        layoutTreeForgetTextures(tree);
    if (layoutSceneIsCurrent(tree)) {
        tree->paintedFor = 0;
        layoutPaintReused(tree, tree->scene->layers.count);
        prLayoutSceneRetain(tree->scene);
        return tree->scene;
    }
    tree->paintedFor = tree->pendingPaint;
    tree->pendingPaint = 0;
    layoutPaintBegin(tree);
    drawRoots(tree);
    PrLayoutScene* scene = allocZeroed<PrLayoutScene>();
    scene->viewportScrollbars = kPaintScrollNone;
    scene->references.storeRelaxed(1);
    scene->pixelRatio = tree->styles->targetPixelRatio;
    scene->caretHidden = tree->carets.hidden;
    scene->hostCanvasColor = prColorFromColor16(tree->canvasColor);
    scene->rootBackground = PrColor{0, 0, 0, 0};
    scene->viewportWheelEvents = tree->viewportWheelEvents;
    scene->dependentScrolls.append(tree->dependentScrolls.span());
    scene->scrollbarsWhileActive = tree->scrollbarsWhileActive;
    const LayoutFragment* viewport = tree->fragment;
    if (viewport != nullptr && viewport->childCount != 0) {
        const LayoutChild& root = viewport->children[0];
        PrLayoutRect canvas = viewport->overflow;
        scene->canvas = layoutRectUnion(canvas, layoutRectAt(root.offset, root.fragment->extent));
        uint32_t rootStyle = layoutTreeNode(tree, root.fragment->node).style;
        if (layoutColorStyle(tree->styles, rootStyle).visibility == PrLayoutVisibility_Visible) {
            scene->canvasDecoration = layoutDecorationStyle(tree->styles, rootStyle);
            // A background that blends draws its color in its group (canvasLayers).
            PrColor background = prColorFromColor16(scene->canvasDecoration.background);
            if (!layoutBackgroundAt(&tree->styles->backgrounds, scene->canvasDecoration.backgroundLayers).blends)
                scene->rootBackground = background;
            scene->canvasLayersHash =
                layoutBackgroundAt(&tree->styles->backgrounds, scene->canvasDecoration.backgroundLayers).hash;
            scene->canvasBorder = layoutRectAt(root.offset, root.fragment->extent);
            scene->canvasViewport = viewport->extent;
            const LayoutScene* previous = tree->scene;
            bool canvasRepainted = tree->canvasRepainted;
            tree->canvasRepainted = false;
            if (!canvasRepainted && previous != nullptr && previous->canvasBorder == scene->canvasBorder &&
                    previous->canvas == scene->canvas && previous->canvasLayersHash == scene->canvasLayersHash &&
                    previous->canvasViewport == scene->canvasViewport &&
                    prMemEquals(&previous->canvasDecoration, &scene->canvasDecoration, sizeof(PrLayoutDecorationStyle))) {
                for (uint32_t i = 0; i < previous->canvasRuns.count; ++i) {
                    prDrawListRetain(previous->canvasRuns.data[i].list);
                    scene->canvasRuns.push(previous->canvasRuns.data[i]);
                }
            } else {
                canvasLayers(tree, root.fragment, scene->canvasBorder, scene->canvas, scene->canvasViewport,
                    scene->canvasRuns);
            }
        }
        // The viewport scrolls the document as the root's overflow says. An axis in which the root's overflow is
        // visible scrolls as auto does.
        PrLayoutBoxStyle overflow = layoutBoxStyle(tree->styles, rootStyle);
        if (overflow.overflowX == PrLayoutOverflow_Visible)
            overflow.overflowX = PrLayoutOverflow_Auto;
        if (overflow.overflowY == PrLayoutOverflow_Visible)
            overflow.overflowY = PrLayoutOverflow_Auto;
        // The scrollport leaves out the room that the viewport keeps for its scrollbars.
        PrLayoutRect port = layoutViewportPort(tree, viewport);
        scene->viewportGutters = layoutFragmentGutters(viewport) != 0;
        if (viewport->box.scrollbars != 0 &&
                (scene->viewportGutters || tree->scrollbarKind == PrLayoutScrollbarKind_Overlay)) {
            scene->viewportScrollbars = scene->scrollbars.count;
            scene->scrollbars.push(scrollbarsOf(tree, tree->root, 0));
        }
        PrLayoutVec portExtent{layoutRectWidth(port), layoutRectHeight(port)};
        PrLayoutRect content = layoutViewportContent(tree, viewport);
        PrLayoutRect range = layoutScrollRange(portExtent, content);
        // The viewport of a paginated tree clips no page to its scrollport: what shows a page clips it to the page's
        // bleed area, as prLayoutTreePaintPage does, at any scroll offset.
        PrLayoutRect clip = port;
        if (tree->pagination.box != nullptr)
            clip = viewport->overflow;
        // The viewport's box holds its scrollbars beside its scrollport.
        scene->boxes.push(LayoutPaintBox{.rect = layoutRectAt(kLayoutVecZero, viewport->extent)});
        scene->scrolls.push(LayoutSceneContainer{
            .node = kPrLayoutNodeNone,
            .parent = kPaintScrollNone,
            .layer = kPaintScrollNone,
            .clip = clip,
            .range = prLayoutScrollRangeFromRect(range),
            .shown = range,
            .portExtent = portExtent,
            .userAxes = layoutUserAxes(overflow),
            .chainAxes = layoutChainAxes(overflow),
            .kind = LayoutContainerKind_Scroll,
            .hit = true,
            .sticky = kPaintScrollNone,
            .box = scene->boxes.count - 1,
        });
        addLayer(tree, scene, root.fragment->node, root.fragment,
            LayoutPieceAt{kLayoutPieceNone, kLayoutPieceNone, kLayoutPieceNone}, root.offset, true, kPaintScrollNone, 0, 0, 0);
        // Each box of the top layer is a layer of its own after the root's, in the viewport's content, or in the
        // viewport if the viewport does not scroll it (layoutRootScrolls). None of the root's effects applies to it.
        for (const LayoutTopLayerBox& box : tree->topLayer) {
            if (box.fragment == nullptr || box.fragment->childCount == 0)
                continue;
            const LayoutChild& top = box.fragment->children[0];
            uint32_t placement = layoutRootScrolls(tree, box.node) ? 0 : kPaintScrollNone;
            addLayer(tree, scene, top.fragment->node, top.fragment,
                LayoutPieceAt{kLayoutPieceNone, kLayoutPieceNone, kLayoutPieceNone}, top.offset, false,
                kPaintScrollNone, placement, 0, 0);
        }
        for (uint32_t i = 0; tree->pagination.box != nullptr && i < tree->pages.count; ++i)
            scene->pages.push(LayoutScenePage{.box = tree->pages.data[i].box, .offset = tree->pages.data[i].offset});
    }
    layoutPaintSweep(tree);
    prLayoutSceneRelease(tree->scene);
    prLayoutSceneRetain(scene);
    tree->scene = scene;
    tree->sceneFragment = tree->fragment;
    tree->sceneTopLayer.clear();
    for (const LayoutTopLayerBox& box : tree->topLayer)
        tree->sceneTopLayer.push(box.fragment);
    return scene;
}

void layoutScenePlay(const LayoutScene* scene, PrDrawList* list, const PrLayoutScenePlayOptions& options, bool content) {
    if (scene->layers.count == 0)
        return;
    // A container scrolls by whole target pixels, so that a scroll moves what it shows by whole pixels.
    RawArray<PrLayoutVec> offsets;
    RawArray<PrLayoutScrollVec> positions;
    layoutSceneScrollOffsets(scene, options.scrolls, options.scrollCount, scene->pixelRatio, offsets, &positions);
    // Plays the content, with the canvas's fill unless `filled`.
    auto play = [&](bool filled) {
        Player player{
            .scene = scene,
            .list = list,
            .options = options,
            .offsets = offsets.data,
            .positions = positions.data,
            .frames = {.scene = scene},
        };
        // A canvas fill also covers the viewport's scrollbar gutters.
        auto fill = [&](PrColor color) {
            if (color.a <= 0)
                return;
            if (scene->viewportGutters) {
                PrRect viewport{
                    0, 0, prLayoutUnitToPx(scene->canvasViewport.x),
                    prLayoutUnitToPx(scene->canvasViewport.y),
                };
                prDrawListRect(list, viewport, {.color = color, .edges = PrDrawEdges_Snapped});
            }
            player.enter(0, kPaintScrollNone);
            prDrawListRect(list, prLayoutRectToPx(scene->canvas), {.color = color, .edges = PrDrawEdges_Snapped});
        };
        // What blends in the root's layer blends with the root's background, in the page group, whose backdrop is
        // transparent and which composites over the color that the host set beneath the root
        // (compositing-1/#pagebackdrop). The root is a backdrop root (filter-effects-2/#BackdropRoot), so a backdrop in
        // the page reads nothing of that color either.
        bool page = pageGrouped(scene);
        if (!filled)
            fill(fillColor(scene));
        if (page) {
            player.closeTo(0);
            PrDrawGroup group = prDrawGroupDefault();
            group.isolated = true;
            group.backdropRoot = true;
            prDrawListPushGroup(list, &group);
            fill(scene->rootBackground);
        }
        player.canvas();
        player.layer(0);
        player.closeTo(0);
        if (page)
            prDrawListPopGroup(list);
        // The top layer plays over the page group and the canvas, in its order.
        for (uint32_t i = scene->layers.data[0].end; i < scene->layers.count; i = scene->layers.data[i].end)
            player.layer(i);
        player.closeTo(0);
        player.reset();
    };
    if (scene->pages.count == 0 || content) {
        play(options.canvasFilled);
    } else {
        // A paginated scene shows each page that its viewport shows on the paper of its sheet, with what it shows of
        // its box and its content clipped to its bleed area, as prLayoutTreePaintPage records it. Nothing plays between
        // or around the sheets.
        PrLayoutVec port = scene->scrolls.data[0].portExtent;
        PrColor16 canvas = prColor16FromColor(fillColor(scene));
        for (uint32_t i = 0; i < scene->pages.count; ++i) {
            const LayoutScenePage& page = scene->pages.data[i];
            PrLayoutPageSheet sheet = prLayoutPageBoxSheet(&page.box);
            PrVec2 at = prLayoutVecToPx(page.offset - PrLayoutVec{sheet.trim.left, sheet.trim.top} - offsets.data[0]);
            PrRect paper = prRectAt(at, prLayoutVecToPx(sheet.extent));
            if (paper.right <= 0 || paper.bottom <= 0 || paper.left >= prLayoutUnitToPx(port.x) ||
                    paper.top >= prLayoutUnitToPx(port.y))
                continue;
            prDrawListRect(list, paper, {.color = PrColor{1, 1, 1, 1}, .edges = PrDrawEdges_Snapped});
            prLayoutPageBoxPaint(&page.box, canvas, at, list);
            prDrawListPushClipRect(list, prRectOffset(prLayoutRectToPx(sheet.bleed), at), PrDrawEdges_Snapped);
            play(true);
            prDrawListPopClip(list);
        }
    }
    // The viewport's scrollbars paint over everything in it, in the viewport's space.
    if (scene->viewportScrollbars != kPaintScrollNone) {
        PrLayoutRect viewport = layoutRectAt(kLayoutVecZero, scene->canvasViewport);
        Player player{
            .scene = scene,
            .list = list,
            .options = options,
            .offsets = offsets.data,
            .positions = positions.data,
            .frames = {.scene = scene},
        };
        drawScrollbars(list, scene->scrollbars.data[scene->viewportScrollbars], viewport, scene->scrolls.data[0],
            positions.data[0], player.scrollbarState(kPrLayoutNodeNone));
        player.reset();
    }
    offsets.reset();
    positions.reset();
}

void layoutSceneDestroy(LayoutScene* scene) {
    scene->pages.reset();
    for (uint32_t i = 0; i < scene->canvasRuns.count; ++i)
        prDrawListRelease(scene->canvasRuns.data[i].list);
    scene->canvasRuns.reset();
    for (uint32_t i = 0; i < scene->pinned.count; ++i)
        prDrawListRelease(scene->pinned.data[i].mask);
    scene->pinned.reset();
    for (uint32_t i = 0; i < scene->segments.count; ++i)
        prDrawListRelease(scene->segments.data[i].list);
    for (uint32_t i = 0; i < scene->effects.count; ++i)
        layoutEffectsReset(&scene->effects.data[i]);
    scene->effects.reset();
    scene->layers.reset();
    scene->transforms.reset();
    scene->scrolls.reset();
    scene->dependentScrolls.reset();
    scene->boxes.reset();
    scene->stickies.reset();
    scene->segments.reset();
    scene->slots.reset();
    scene->scrollbars.reset();
    scene->regions.reset();
    scene->taken.reset();
    scene->raised.reset();
    prMemoryFree(scene);
}

uint32_t layoutSceneSampleTracks(const LayoutScene* scene, const PrLayoutTrack* PR_NULLABLE tracks, uint32_t count,
        double time, const PrLayoutSceneScroll* PR_NULLABLE scrolls, uint32_t scrollCount, RawArray<PrLayoutVec>& offsets,
        RawArray<PrLayoutSceneEffect>& out) {
    uint32_t start = out.count;
    uint32_t sampled = 0;
    bool offsetsFound = false;
    for (uint32_t i = 0; i < count; ++i) {
        const PrLayoutTrack& track = tracks[i];
        double timelineTime = time;
        bool atLimit = false;
        if (track.scrolled) {
            uint32_t container = layoutSceneNodeScroll(scene, track.scroll.container);
            if (container == kPaintScrollNone)
                continue;
            if (!offsetsFound)
                layoutSceneScrollOffsets(scene, scrolls, scrollCount, 0, offsets);
            offsetsFound = true;
            timelineTime = prLayoutTrackScrollTime(&track.scroll, offsets.data[container], &atLimit);
        }
        PrVec2 reference{0, 0};
        if (track.effect == PrLayoutEffect_Transform) {
            for (uint32_t k = 0; k < scene->layers.count; ++k) {
                const LayoutSceneLayer& layer = scene->layers.data[k];
                if (layer.node == track.node && layer.transform != kPaintScrollNone) {
                    reference = scene->transforms.data[layer.transform].resolved.reference;
                    break;
                }
            }
        }
        float opacity = 1;
        PrMatrix4 matrix = prMatrix4Identity();
        if (!prLayoutTrackSample(&track, timelineTime, atLimit, reference, &opacity, &matrix))
            continue;
        uint32_t at = start;
        while (at < out.count && out.data[at].node != track.node)
            ++at;
        if (at == out.count) {
            PrLayoutSceneEffect& made = out.emplace();
            made = PrLayoutSceneEffect{};
            made.node = track.node;
            made.opacity = 1;
            made.transform = prMatrix4Identity();
        }
        PrLayoutSceneEffect& effect = out.data[at];
        if (track.effect == PrLayoutEffect_Opacity) {
            effect.flags |= PrLayoutSceneEffectFlag_Opacity;
            effect.opacity = opacity;
        } else {
            effect.flags |= PrLayoutSceneEffectFlag_Transform;
            effect.transform = matrix;
        }
        ++sampled;
    }
    return sampled;
}

uint32_t layoutSceneNodeScroll(const LayoutScene* scene, PrLayoutNode node) {
    for (uint32_t i = 0; i < scene->scrolls.count; ++i) {
        if (scene->scrolls.data[i].node == node && scene->scrolls.data[i].kind == LayoutContainerKind_Scroll)
            return i;
    }
    return kPaintScrollNone;
}

void layoutSceneScrollOffsets(const LayoutScene* scene, const PrLayoutSceneScroll* PR_NULLABLE scrolls, uint32_t count,
        float pixelRatio, RawArray<PrLayoutVec>& out, RawArray<PrLayoutScrollVec>* PR_NULLABLE positions) {
    out.resize(scene->scrolls.count);
    if (positions != nullptr)
        positions->resize(scene->scrolls.count);
    double ratio = double(pixelRatio);
    // Rounds raw units to whole target pixels, half up.
    auto snap = [&](int64_t raw) {
        double px = double(raw) / double(kPrLayoutUnitsPerPx);
        return int64_t(prF64Round(prF64Floor(px * ratio + 0.5) / ratio * double(kPrLayoutUnitsPerPx)));
    };
    // Offsets given in the scene's order are each found at the next position. Offsets in any other order are searched
    // for.
    uint32_t next = 0;
    for (uint32_t i = 0; i < scene->scrolls.count; ++i) {
        const LayoutSceneContainer& s = scene->scrolls.data[i];
        out.data[i] = kLayoutVecZero;
        if (positions != nullptr)
            positions->data[i] = PrLayoutScrollVec{};
        if (s.kind != LayoutContainerKind_Scroll)
            continue;
        uint32_t at = next < count && scrolls[next].node == s.node ? next : kArrayMissing;
        for (uint32_t k = 0; k < count && at == kArrayMissing; ++k)
            at = scrolls[k].node == s.node ? k : kArrayMissing;
        if (at == kArrayMissing)
            continue;
        PrLayoutScrollVec position = prLayoutScrollClamp(scrolls[at].offset, s.range);
        if (ratio != 0)
            position = PrLayoutScrollVec{snap(position.x), snap(position.y)};
        if (positions != nullptr)
            positions->data[i] = position;
        // What a window of a longer content lays out scrolls by the offset less its base, within what it lays out.
        PrLayoutVec offset = prLayoutScrollVecToVec(position - s.base);
        if (s.windowed != 0) {
            PrLayoutVec within = layoutScrollClamp(offset, s.shown);
            offset.x = (s.windowed & PrLayoutScrollFlag_X) != 0 ? within.x : offset.x;
            offset.y = (s.windowed & PrLayoutScrollFlag_Y) != 0 ? within.y : offset.y;
        }
        out.data[i] = offset;
        next = at + 1;
    }
    // A container comes after the containers around it, so the offsets of a sticky box's scroll container and of the
    // sticky boxes between them are known by the time it is reached.
    for (uint32_t i = 0; i < scene->scrolls.count; ++i) {
        const LayoutSceneContainer& s = scene->scrolls.data[i];
        if (s.sticky == kPaintScrollNone)
            continue;
        const LayoutSticky& sticky = scene->stickies.data[s.sticky];
        PrLayoutVec around = kLayoutVecZero;
        PrLayoutVec limitAround = kLayoutVecZero;
        uint32_t skipped = 0;
        uint32_t at = s.parent;
        for (; at != kPaintScrollNone && scene->scrolls.data[at].kind != LayoutContainerKind_Scroll;
                at = scene->scrolls.data[at].parent) {
            if (scene->scrolls.data[at].kind != LayoutContainerKind_Sticky)
                continue;
            around = around - out.data[at];
            if (skipped++ >= sticky.limitSkips)
                limitAround = limitAround - out.data[at];
        }
        PrLayoutVec scroll = at != kPaintScrollNone ? out.data[at] : kLayoutVecZero;
        out.data[i] = kLayoutVecZero - layoutStickyShift(sticky, scroll, around, limitAround);
    }
}

LayoutScrollHit layoutSceneScrollAt(const LayoutScene* scene, PrLayoutVec point,
        const PrLayoutSceneEffect* PR_NULLABLE effects, uint32_t count, const PrLayoutVec* offsets) {
    if (scene->layers.count == 0 || !layoutRectContains(scene->scrolls.data[0].clip, point))
        return LayoutScrollHit{kPaintScrollNone, kPaintScrollNone, kLayoutVecZero, false, false};
    ScrollFinder finder{
        .scene = scene,
        .effects = effects,
        .count = count,
        .offsets = offsets,
        .found = 0,
        .slot = kPaintScrollNone,
        .slotPoint = kLayoutVecZero,
        .blocks = scene->viewportWheelEvents == PrLayoutWheelEvents_Blocking,
        .covered = false,
        .frames = Frames{scene, {}, {}},
    };
    for (uint32_t i = 0; i < scene->layers.count; i = scene->layers.data[i].end)
        finder.layer(i, point);
    finder.frames.reset();
    return LayoutScrollHit{
        scrollerOf(scene, finder.found), finder.slot, finder.slotPoint, finder.blocks,
        finder.covered,
    };
}

uint32_t layoutSceneScrollNext(const LayoutScene* scene, uint32_t scroll) {
    // A container that no container holds, as a fixed box's is, is in the viewport, its containing block, so what it
    // cannot take goes to the viewport.
    uint32_t around = containerAround(scene, scroll);
    if (around == kPaintScrollNone && scroll != 0)
        around = 0;
    return scrollerOf(scene, around);
}

bool layoutSceneScrollDepends(const LayoutScene* scene, uint32_t scroll) {
    const LayoutSceneContainer& c = scene->scrolls.data[scroll];
    if (c.kind != LayoutContainerKind_Scroll)
        return false;
    for (PrLayoutNode node : scene->dependentScrolls) {
        if (node == c.node)
            return true;
    }
    return false;
}

} // namespace pr_impl

using namespace pr_impl;

const PrLayoutScene* prLayoutTreeScene(PrLayoutTree* tree) {
    return layoutScene(tree);
}

bool prLayoutTreeSceneIsCurrent(const PrLayoutTree* tree) {
    return layoutSceneIsCurrent(tree);
}

void prLayoutSceneRetain(const PrLayoutScene* scene) {
    scene->references.fetchAddRelaxed(1);
}

void prLayoutSceneRelease(const PrLayoutScene* PR_NULLABLE scene) {
    if (scene != nullptr && scene->references.fetchSub(1) == 1)
        layoutSceneDestroy(const_cast<PrLayoutScene*>(scene));
}

PrLayoutScenePlayOptions prLayoutScenePlayOptionsDefault(void) {
    PrLayoutScenePlayOptions options{};
    options.effects = nullptr;
    options.effectCount = 0;
    options.scrolls = nullptr;
    options.scrollCount = 0;
    options.scrollbarOpacity = 1;
    options.embed = nullptr;
    options.embedContext = nullptr;
    return options;
}

uint32_t prLayoutSceneSampleTracks(const PrLayoutScene* scene, const PrLayoutTrack* PR_NULLABLE tracks,
        uint32_t trackCount, double time, const PrLayoutSceneScroll* PR_NULLABLE scrolls, uint32_t scrollCount,
        PrLayoutSceneEffect* PR_NULLABLE out, uint32_t capacity) {
    RawArray<PrLayoutSceneEffect> effects;
    RawArray<PrLayoutVec> offsets;
    layoutSceneSampleTracks(scene, tracks, trackCount, time, scrolls, scrollCount, offsets, effects);
    offsets.reset();
    for (uint32_t i = 0; i < effects.count && i < capacity; ++i)
        out[i] = effects.data[i];
    uint32_t total = effects.count;
    effects.reset();
    return total;
}

void prLayoutScenePlay(const PrLayoutScene* scene, PrDrawList* list, const PrLayoutScenePlayOptions* PR_NULLABLE options) {
    PrLayoutScenePlayOptions played = options != nullptr ? *options : prLayoutScenePlayOptionsDefault();
    layoutScenePlay(scene, list, played);
}

PrColor16 prLayoutSceneCanvasColor(const PrLayoutScene* scene) {
    return prColor16FromColor(fillColor(scene));
}

uint32_t prLayoutSceneEmbeds(const PrLayoutScene* scene, PrLayoutSceneEmbed* PR_NULLABLE out, uint32_t capacity) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < scene->slots.count; ++i) {
        const LayoutSceneSlot& slot = scene->slots.data[i];
        if (slot.kind != LayoutSlotKind_Embed)
            continue;
        if (count < capacity) {
            out[count] = PrLayoutSceneEmbed{
                slot.embed, slot.node,
                PrLayoutVec{layoutRectWidth(slot.box), layoutRectHeight(slot.box)},
            };
        }
        ++count;
    }
    return count;
}

uint32_t prLayoutSceneLayerCount(const PrLayoutScene* scene) {
    return scene->layers.count;
}

bool prLayoutSceneHasLayer(const PrLayoutScene* scene, PrLayoutNode node) {
    for (uint32_t i = 0; i < scene->layers.count; ++i) {
        if (scene->layers.data[i].node == node)
            return true;
    }
    return false;
}

bool prLayoutSceneHasScroll(const PrLayoutScene* scene, PrLayoutNode node) {
    return layoutSceneNodeScroll(scene, node) != kPaintScrollNone;
}

PrLayoutNode prLayoutSceneScrollerAt(const PrLayoutScene* scene, PrLayoutVec point,
        const PrLayoutSceneScroll* PR_NULLABLE scrolls, uint32_t count) {
    RawArray<PrLayoutVec> offsets;
    layoutSceneScrollOffsets(scene, scrolls, count, 0, offsets);
    LayoutScrollHit hit = layoutSceneScrollAt(scene, point, nullptr, 0, offsets.data);
    offsets.reset();
    return hit.scroll != kPaintScrollNone ? scene->scrolls.data[hit.scroll].node : PrLayoutNode(kPrLayoutNodeNone);
}

uint32_t prLayoutSceneScrolls(const PrLayoutTree* tree, const PrLayoutScene* scene,
        PrLayoutSceneScroll* PR_NULLABLE out, uint32_t capacity) {
    uint32_t total = 0;
    for (uint32_t i = 0; i < scene->scrolls.count; ++i) {
        const LayoutSceneContainer& s = scene->scrolls.data[i];
        if (s.kind != LayoutContainerKind_Scroll)
            continue;
        if (total < capacity) {
            PrLayoutScrollVec offset{};
            if (s.node == kPrLayoutNodeNone || prLayoutNodeIsValid(tree, s.node))
                offset = layoutNodeScrollOffset(tree, layoutNodeIndex(tree, s.node));
            out[total] = PrLayoutSceneScroll{s.node, prLayoutScrollClamp(offset, s.range)};
        }
        ++total;
    }
    return total;
}

void prLayoutTreePaint(PrLayoutTree* tree, PrDrawList* list) {
    const PrLayoutScene* scene = layoutScene(tree);
    RawArray<PrLayoutSceneScroll> scrolls;
    scrolls.resize(prLayoutSceneScrolls(tree, scene, nullptr, 0));
    prLayoutSceneScrolls(tree, scene, scrolls.data, scrolls.count);
    PrLayoutScenePlayOptions options = prLayoutScenePlayOptionsDefault();
    options.scrolls = scrolls.data;
    options.scrollCount = scrolls.count;
    layoutScenePlay(scene, list, options);
    scrolls.reset();
    prLayoutSceneRelease(scene);
}

void prLayoutNodeDraw(PrLayoutTree* tree, PrLayoutNode root, PrDrawList* list) {
    LayoutNodeIndex index = layoutNodeIndex(tree, root);
    for (uint32_t i = 0; i < tree->roots.count; ++i) {
        const LayoutLaidRoot& laid = tree->roots.data[i];
        if (laid.node != index)
            continue;
        if (tree->painting != kPrLayoutNodeNone)
            tree->rootReaders.push(LayoutRootReader{tree->painting, index});
        tree->textures->drawings.drewRoot = true;
        if (laid.drawing != nullptr)
            prDrawListEmbed(list, laid.drawing, PrDVec2{0, 0});
        return;
    }
}

const PrLayoutScene* PR_NULLABLE prLayoutNodeScene(const PrLayoutTree* tree, PrLayoutNode root) {
    LayoutNodeIndex index = layoutNodeIndex(tree, root);
    for (uint32_t i = 0; i < tree->roots.count; ++i) {
        const LayoutLaidRoot& laid = tree->roots.data[i];
        if (laid.node != index || laid.scene == nullptr)
            continue;
        prLayoutSceneRetain(laid.scene);
        return laid.scene;
    }
    return nullptr;
}

uint64_t prLayoutNodeDrawingRevision(const PrLayoutTree* tree, PrLayoutNode root) {
    LayoutNodeIndex index = layoutNodeIndex(tree, root);
    for (uint32_t i = 0; i < tree->roots.count; ++i) {
        if (tree->roots.data[i].node == index)
            return tree->roots.data[i].revision;
    }
    return 0;
}
