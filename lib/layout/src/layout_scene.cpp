// Scenes: a paint's chunks embedded in a picture of lib/draw, with what plays and a user's scroll read of them, and
// played as plays of that picture.

#include "layout/src/layout_scene.h"

#include "pr/alloc.h"
#include "pr/bit_cast.h"
#include "pr/draw_items.h"
#include "pr/hash.h"
#include "pr/path.h"
#include "pr/perf.h"

#include "layout/src/layout_record.h"
#include "layout/src/layout_scrollbar.h"
#include "layout/src/layout_walk.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Assembling

// The slot of a paginated scene's sheets that the scene's content fills.
constexpr uint64_t kSheetsContent = 0x5ee75;

// Returns true if `matrix` is the identity.
bool matrixIsIdentity(const PrMatrix4& matrix) {
    return prMemEquals(&matrix, &kLayoutTransformIdentity.matrix, sizeof(PrMatrix4));
}

// Returns the scene's container `id` (layoutNodeContainer), or kPaintScrollNone.
uint32_t containerOf(const LayoutScene* scene, LayoutNodeIndex id) {
    uint32_t at = scene->scrollIndex.find(id, [&](uint32_t k) { return scene->scrolls.data[k].id; });
    return at != kHashMissing ? at : kPaintScrollNone;
}

// Returns the index of the layer of `node` in the scene, or kHashMissing.
uint32_t layerOf(const LayoutScene* scene, PrLayoutNode node) {
    return scene->layerIndex.find(node, [&](uint32_t at) { return scene->layers.data[at].node; });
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

// Draws `scrollbars` into `list`, a recorder, over the box's inner border edge `inner`, with the thumbs placed for the
// scroll offset `offset` of their container `container`, as `state` shows them (layoutScrollbarParts). A track that
// takes room fills it, with a line along each of its long edges, and the corner between two scrollbars takes the
// track's color. An overlay draws only its thumb, over its track and its inner edge's line while it shows wide. A thumb
// is a capsule, of a shade nearer the contrast of its color while the pointer is over it, and nearer still while it is
// held.
void drawScrollbars(PrDrawRecorder* list, const LayoutSceneScrollbars& scrollbars, PrLayoutRect inner,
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
    layoutPushClipRect(list, shape.inner, PrDrawEdges_Snapped);
    bool grouped = state.opacity < 1;
    if (grouped) {
        PrDrawLayer group = prDrawLayerDefault();
        group.opacity = state.opacity;
        prDrawPushLayer(list, &group);
    }
    for (uint32_t axis = 0; axis < 2; ++axis) {
        if (!parts.tracks[axis])
            continue;
        PrLayoutScrollFlags flag = axis == 0 ? PrLayoutScrollFlag_X : PrLayoutScrollFlag_Y;
        const PrRect& track = parts.track[axis];
        bool wide = (shape.wide & flag) != 0;
        if (!overlay || wide) {
            layoutDrawRect(list, track, {.color = colors[PrLayoutScrollbarColor_Track]});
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
            layoutDrawRect(list, innerLine, {.color = colors[PrLayoutScrollbarColor_InnerEdge]});
            if (!overlay)
                layoutDrawRect(list, outerLine, {.color = colors[PrLayoutScrollbarColor_OuterEdge]});
        }
        if (!parts.thumbs[axis])
            continue;
        PrColor16 color = colors[PrLayoutScrollbarColor_Thumb];
        if ((state.pressed & flag) != 0)
            color = shaded(color, 0.35f);
        else if ((state.thumbHovered & flag) != 0)
            color = shaded(color, 0.15f);
        const PrRect& t = parts.thumb[axis];
        float thickness = parts.thickness[axis];
        PrRect thumb{t.left, t.top, t.right, t.top + thickness};
        if (axis == 1)
            thumb = PrRect{t.left, t.top, t.left + thickness, t.bottom};
        layoutDrawCornerRect(list, prCornerRectRound(thumb, thickness / 2), {.color = color});
    }
    if (parts.cornered)
        layoutDrawRect(list, parts.corner, {.color = colors[PrLayoutScrollbarColor_Track]});
    if (grouped)
        prDrawPop(list);
    prDrawPop(list);
}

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

// Returns the values of a layer's plane as a play with the effects `effects` gives them, at the scroll offsets
// `offsets`, or at none if null.
LayoutPlaneValues planeValues(const LayoutScene* scene, const LayoutSceneLayer& layer,
        const PrLayoutSceneEffect* PR_NULLABLE effects, uint32_t count, const PrLayoutVec* PR_NULLABLE offsets) {
    LayerEffects e = layerEffects(scene, layer, effects, count);
    if (e.transform == nullptr)
        return LayoutPlaneValues{.opacity = e.opacity};
    const LayoutSceneTransform& t = *e.resolved;
    PrLayoutVec scroll = kLayoutVecZero;
    if (t.perspectiveScroll != kPaintScrollNone && offsets != nullptr)
        scroll = offsets[t.perspectiveScroll];
    return layoutPlaneValues(t.resolved, e.transform, e.opacity, scroll);
}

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

// Opens the turn of the viewport's content in `recorder`, which clips to the viewport's clip and scrolls by its offset.
void openViewport(const LayoutScene* scene, PrDrawRecorder* recorder) {
    const LayoutSceneContainer& c = scene->scrolls.data[0];
    layoutPushClipRect(recorder, prLayoutRectToPx(c.clip), PrDrawEdges_Snapped);
    const float far = kPrF32Infinity;
    PrRect range = c.kind == LayoutContainerKind_Scroll ? PrRect{-far, -far, far, far} : PrRect{};
    prDrawPushScroll(recorder, layoutKey(LayoutKeyKind_Container, kLayoutContainerViewport), range);
}

void closeViewport(PrDrawRecorder* recorder) {
    prDrawPop(recorder);
    prDrawPop(recorder);
}

// Assembles a scene from a paint's chunks, made current from the root's: adds each chunk's layer and what its recording
// names to the scene, from the root's down, each layer after the layer it is in, and then records the scene's picture
// around the root's body.
struct Assembler {
    LayoutTree* tree;
    LayoutPaintCache* cache;
    LayoutScene* scene;
    RawArray<PrLayoutVec> origins;          // by layer: its border box's top left in its frame
    RawArray<LayoutNodeIndex> parents;      // by container: the container around it, as the recording names it
    RawArray<LayoutNodeIndex> scrollers;    // by transform: the box whose scroll moves the perspective origin
    struct Pin {
        LayoutPaintPinned pinned;
        PrLayoutVec origin;                 // its chunk's recording's space in the scene's
    };
    RawArray<Pin> pins;

    void reset() {
        origins.reset();
        parents.reset();
        scrollers.reset();
        pins.reset();
    }

    // Adds the layer of `chunk`, whose box is at `offset` in the space of its parent layer `parent`, then what its
    // recording names, and then the layers in it.
    void add(const LayoutPaintChunk& chunk, PrLayoutVec offset, uint32_t parent) {
        uint32_t index = scene->layers.count;
        LayoutSceneLayer layer{
            .node = layoutNodeName(tree, chunk.node),
            .parent = parent,
            .offset = offset,
            .extent = chunk.fragment->extent,
            .transform = kPaintScrollNone,
            .opacity = layoutEffectStyle(tree->styles, layoutTreeNode(tree, chunk.node).style).opacity,
            .isolates = chunk.isolates,
            .effected = chunk.effects != nullptr,
            .opacityScope = chunk.opacityScope,
        };
        if (chunk.planed) {
            layer.transform = scene->transforms.count;
            scene->transforms.push(LayoutSceneTransform{chunk.transform, kPaintScrollNone, chunk.transformed});
            scrollers.push(chunk.transform.scroller);
        }
        scene->layers.push(layer);
        PrLayoutVec around = parent != kPaintScrollNone ? origins.data[parent] : kLayoutVecZero;
        origins.push(chunk.framed ? kLayoutVecZero : around + offset);
        const LayoutPaintNames& names = chunk.names;
        for (const LayoutPaintContainer& c : names.containers) {
            if (containerOf(scene, c.id) != kPaintScrollNone)
                continue;
            // What moves a sticky box is found anew for each scene, since it reads the layout of boxes around the
            // recording that holds the box.
            uint32_t sticky = kPaintScrollNone;
            LayoutSticky found{};
            if (c.kind == LayoutContainerKind_Sticky && layoutStickyFind(tree, layoutContainerBox(c.id), &found)) {
                sticky = scene->stickies.count;
                scene->stickies.push(found);
            }
            scene->scrollIndex.insert(c.id, scene->scrolls.count);
            parents.push(c.parent);
            LayoutNodeIndex box = layoutContainerBox(c.id);
            LayoutSceneContainer made{
                .node = layoutNodeName(tree, box),
                .id = c.id,
                .range = prLayoutScrollRangeFromRect(c.range),
                .shown = c.range,
                .portExtent = c.portExtent,
                .userAxes = c.userAxes,
                .chainAxes = c.chainAxes,
                .kind = c.kind,
                .hit = c.hit,
                .sticky = sticky,
            };
            const LayoutScrollWindow* window = c.kind == LayoutContainerKind_Scroll ? layoutScrollWindow(tree, box) : nullptr;
            if (window != nullptr) {
                const PrLayoutBoxStyle& style = layoutBoxStyle(tree->styles, layoutTreeNode(tree, box).style);
                made.range = layoutNodeScrollRange(tree, box, style, c.portExtent, c.range);
                made.base = window->base;
                made.windowed = window->axes;
            }
            scene->scrolls.push(made);
        }
        for (const LayoutPaintSlot& slot : names.slots) {
            uint32_t scrollbars = kPaintScrollNone;
            if (slot.kind == LayoutSlotKind_Scrollbars) {
                scrollbars = scene->scrollbars.count;
                scene->scrollbars.push(scrollbarsOf(tree, slot.node, containerOf(scene, slot.node)));
            }
            scene->slots.push(LayoutSceneSlot{
                slot.embed, layoutSlotKey(slot.kind, slot.kind == LayoutSlotKind_Embed ? slot.embed : slot.node),
                layoutNodeName(tree, slot.node), slot.extent, slot.kind, slot.hit, scrollbars,
            });
        }
        for (const LayoutPaintPinned& p : names.pins)
            pins.push(Pin{p, origins.data[index]});
        for (const LayoutPaintLayer& l : names.layers) {
            const LayoutPaintChunk* inner = layoutPaintFind(*cache, l.node, l.fragment, l.opening);
            if (inner != nullptr)
                add(*inner, l.offset, index);
        }
    }

    // Fills the canvas with `color`, and the viewport's scrollbar gutters with it.
    void fill(PrDrawRecorder* recorder, PrColor color) {
        if (color.a <= 0)
            return;
        if (scene->viewportGutters)
            layoutDrawRect(recorder, PrRect{
                0, 0, prLayoutUnitToPx(scene->canvasViewport.x), prLayoutUnitToPx(scene->canvasViewport.y),
            }, {.color = color, .edges = PrDrawEdges_Snapped});
        openViewport(scene, recorder);
        layoutDrawRect(recorder, prLayoutRectToPx(scene->canvas), {.color = color, .edges = PrDrawEdges_Snapped});
        closeViewport(recorder);
    }

    // Embeds the body of `chunk` at `offset`, in the viewport's content or outside it as its attach says.
    void embedAttached(PrDrawRecorder* recorder, const LayoutPaintChunk& chunk, PrLayoutVec offset) {
        if (chunk.body == nullptr)
            return;
        bool scrolled = chunk.attach == kLayoutContainerViewport;
        if (scrolled)
            openViewport(scene, recorder);
        prDrawEmbed(recorder, chunk.body, layoutOffset(offset));
        if (scrolled)
            closeViewport(recorder);
    }

    // Records the scene's picture: the canvas's fill, which a play may leave out, then the root's layer in the page
    // group if something blends in it, over the root's background layers, then the layers of the top layer's boxes in
    // their order, `tops` at `topOffsets`, and the viewport's scrollbars over everything. The root's chunk's body is at
    // `offset`, in the viewport's content or outside it as its attach says, and so is each of the top layer's.
    void top(const LayoutPaintChunk* PR_NULLABLE root, PrLayoutVec offset, Span<const LayoutPaintChunk* const> tops = {},
            Span<const PrLayoutVec> topOffsets = {}) {
        PrDrawRecorder* recorder = layoutRecorderBegin(tree->textures);
        bool page = pageGrouped(scene);
        if (root != nullptr) {
            // What blends in the root's layer blends with the root's background, in the page group, whose backdrop is
            // transparent and which composites over the color that the host set beneath the root
            // (compositing-1/#pagebackdrop). The root is a backdrop root (filter-effects-2/#BackdropRoot), so a
            // backdrop in the page reads nothing of that color either.
            PrDrawLayer filled = prDrawLayerDefault();
            filled.key = layoutKey(LayoutKeyKind_Fill, 0);
            prDrawPushLayer(recorder, &filled);
            fill(recorder, fillColor(scene));
            prDrawPop(recorder);
            if (page) {
                PrDrawLayer group = prDrawLayerDefault();
                group.isolated = true;
                group.backdropRoot = true;
                prDrawPushLayer(recorder, &group);
                fill(recorder, scene->rootBackground);
            }
            // The root's background layers, over the canvas in the viewport's content. A layer fixed to the viewport is
            // moved back by the viewport's offset.
            bool scrolled = scene->canvasRuns.count != 0 || root->attach == kLayoutContainerViewport;
            if (scrolled)
                openViewport(scene, recorder);
            for (uint32_t i = 0; i < scene->canvasRuns.count; ++i) {
                const LayoutSceneCanvasRun& run = scene->canvasRuns.data[i];
                if (!run.fixed) {
                    prDrawEmbed(recorder, run.picture, PrDVec2{0, 0});
                    continue;
                }
                uint64_t key = layoutKey(LayoutKeyKind_Pin, (uint64_t(0xffffff) << 24) + i);
                const float far = kPrF32Infinity;
                prDrawPushScroll(recorder, key, PrRect{-far, -far, far, far});
                prDrawEmbed(recorder, run.picture, PrDVec2{0, 0});
                prDrawPop(recorder);
                scene->pins.push(LayoutScenePin{key, kLayoutVecZero, 0, true});
            }
            if (scrolled && root->attach != kLayoutContainerViewport)
                closeViewport(recorder);
            if (root->body != nullptr)
                prDrawEmbed(recorder, root->body, layoutOffset(offset));
            if (scrolled && root->attach == kLayoutContainerViewport)
                closeViewport(recorder);
            if (page)
                prDrawPop(recorder);
        }
        for (uint32_t i = 0; i < tops.count(); ++i)
            embedAttached(recorder, *tops[i], topOffsets[i]);
        if (scene->viewportScrollbars != kPaintScrollNone) {
            prDrawSlot(recorder, scene->viewportSlot, PrRect{
                0, 0, prLayoutUnitToPx(scene->canvasViewport.x), prLayoutUnitToPx(scene->canvasViewport.y),
            });
        }
        scene->picture = layoutRecorderFinish(tree->textures, recorder);
    }

    // Finds what the containers, transforms and pins gathered name by node.
    void finish() {
        for (uint32_t i = 0; i < scene->scrolls.count; ++i) {
            uint32_t at = containerOf(scene, parents.data[i]);
            scene->scrolls.data[i].parent = at != i ? at : kPaintScrollNone;
        }
        for (uint32_t i = 0; i < scene->transforms.count; ++i)
            scene->transforms.data[i].perspectiveScroll =
                scrollers.data[i] != kPrLayoutNodeNone ? containerOf(scene, scrollers.data[i]) : kPaintScrollNone;
        for (const Pin& p : pins) {
            bool viewport = p.pinned.pin == LayoutPaintPin_Viewport;
            uint32_t at = containerOf(scene, p.pinned.container);
            if (at != kPaintScrollNone || viewport)
                scene->pins.push(LayoutScenePin{p.pinned.key, p.pinned.base + p.origin, at, viewport});
        }
        scene->layerIndex.rebuild(scene->layers.count, [&](uint32_t at) { return scene->layers.data[at].node; });
        scene->caretsHidden = tree->carets.hidden;
        reset();
    }
};

// Records the sheet of each page of a paginated scene (LayoutScenePage::sheet): its paper and box at the page's offset
// in the viewport's content, less the trim, and its bleed area, which shows the content.
void buildSheets(LayoutTree* tree, LayoutScene* scene) {
    PrColor16 canvas = prColor16FromColor(fillColor(scene));
    for (LayoutScenePage& page : scene->pages) {
        PrDrawRecorder* recorder = layoutRecorderBegin(tree->textures);
        PrLayoutPageSheet sheet = prLayoutPageBoxSheet(&page.box);
        PrLayoutVec at = page.offset - PrLayoutVec{sheet.trim.left, sheet.trim.top};
        layoutPushTransform(recorder, layoutTranslation(at));
        layoutDrawRect(recorder, prRectAt(PrVec2{0, 0}, prLayoutVecToPx(sheet.extent)),
            {.color = PrColor{1, 1, 1, 1}, .edges = PrDrawEdges_Snapped});
        prLayoutPageBoxPaint(&page.box, canvas, PrVec2{0, 0}, recorder);
        layoutPushClipRect(recorder, prLayoutRectToPx(sheet.bleed), PrDrawEdges_Snapped);
        layoutPushTransform(recorder, layoutTranslation(kLayoutVecZero - at));
        prDrawSlot(recorder, kSheetsContent, prLayoutRectToPx(layoutRectMoved(sheet.bleed, at)));
        prDrawPop(recorder);
        prDrawPop(recorder);
        prDrawPop(recorder);
        page.paper = layoutRectAt(at, sheet.extent);
        page.sheet = layoutRecorderFinish(tree->textures, recorder);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Playing

// Returns how the scrollbars of `node` show (PrLayoutScenePlayOptions::scrollbars).
PrLayoutScrollbarState scrollbarState(const PrLayoutScenePlayOptions& options, PrLayoutNode node) {
    for (uint32_t i = 0; i < options.scrollbarCount; ++i) {
        if (options.scrollbars[i].node == node)
            return options.scrollbars[i];
    }
    return PrLayoutScrollbarState{.node = node, .opacity = options.scrollbarOpacity};
}

// Appends to `out` the values of a play of the scene with the scroll offsets `offsets` (layoutSceneScrollOffsets) and
// `options`' effects, which leave out the canvas's fill if `filled`: those of each key of the scene's picture that
// differ from what the picture holds.
void addValues(const LayoutScene* scene, const PrLayoutScenePlayOptions& options, const PrLayoutVec* offsets,
        bool filled, RawArray<PrDrawValue>& out) {
    auto scroll = [&](uint64_t key, PrLayoutVec offset) {
        if (offset != kLayoutVecZero)
            out.push(PrDrawValue{.key = key, .flags = PrDrawValueFlag_Scroll, .scroll = layoutOffset(offset)});
    };
    for (uint32_t i = 0; i < scene->scrolls.count; ++i)
        scroll(layoutKey(LayoutKeyKind_Container, scene->scrolls.data[i].id), offsets[i]);
    for (const LayoutScenePin& pin : scene->pins) {
        if (pin.viewport) {
            PrLayoutVec played = pin.base;
            for (uint32_t c = pin.index; c != kPaintScrollNone; c = scene->scrolls.data[c].parent)
                played = played - offsets[c];
            scroll(pin.key, played);
        } else if (pin.index != kPaintScrollNone) {
            scroll(pin.key, kLayoutVecZero - offsets[pin.index]);
        }
    }
    for (const LayoutSceneLayer& l : scene->layers) {
        if (l.transform == kPaintScrollNone) {
            float opacity = layerEffects(scene, l, options.effects, options.effectCount).opacity;
            if (l.opacityScope && opacity != 1)
                out.push(PrDrawValue{
                    .key = layoutKey(LayoutKeyKind_Opacity, l.node),
                    .flags = PrDrawValueFlag_Opacity,
                    .opacity = opacity,
                });
            continue;
        }
        // The body holds its plane with no transform and opaque, and its opacity group opaque. A projected plane holds
        // the layer's opacity, as one with no effects does, since its group is drawn whole where the plane lands.
        LayoutPlaneValues v = planeValues(scene, l, options.effects, options.effectCount, offsets);
        bool holds = v.projected || !l.effected;
        if (l.opacityScope && !holds && v.opacity != 1)
            out.push(PrDrawValue{
                .key = layoutKey(LayoutKeyKind_Opacity, l.node),
                .flags = PrDrawValueFlag_Opacity,
                .opacity = v.opacity,
            });
        LayoutPlaneNode played = layoutPlaneNode(v, v.projected, holds);
        PrDrawValue value{.key = layoutKey(LayoutKeyKind_Plane, l.node), .opacity = played.opacity};
        if (played.opacity != 1)
            value.flags |= PrDrawValueFlag_Opacity;
        if (played.projected) {
            value.projection = played.projection;
            value.flags |= PrDrawValueFlag_Projection;
        } else if (played.transformed) {
            value.transform = played.transform;
            value.flags |= PrDrawValueFlag_Transform;
        }
        if (value.flags != 0)
            out.push(value);
    }
    if (filled)
        out.push(PrDrawValue{.key = layoutKey(LayoutKeyKind_Fill, 0), .flags = PrDrawValueFlag_Opacity, .opacity = 0});
    if (scene->caretsHidden)
        out.push(PrDrawValue{.key = layoutKey(LayoutKeyKind_Caret, 0), .flags = PrDrawValueFlag_Opacity, .opacity = 0});
}

// Returns the picture that the player keeps under `key` if it was drawn from `inputs`, or null, in which case the
// caller draws it and keeps it (keptPicture).
const PrDrawPicture* PR_NULLABLE keptPicture(LayoutPlayer* player, uint64_t key, uint64_t inputs) {
    for (LayoutPlayerKept& k : player->kept) {
        if (k.key == key && k.inputs == inputs) {
            k.played = player->plays;
            return k.picture;
        }
    }
    return nullptr;
}

void keepPicture(LayoutPlayer* player, uint64_t key, uint64_t inputs, const PrDrawPicture* picture) {
    for (LayoutPlayerKept& k : player->kept) {
        if (k.key == key) {
            prDrawPictureRelease(k.picture);
            k = LayoutPlayerKept{key, inputs, picture, player->plays};
            return;
        }
    }
    player->kept.push(LayoutPlayerKept{key, inputs, picture, player->plays});
}

// Draws the scrollbars of the scene's slot `slot`, or of the viewport for null, as `options` show them with their
// containers' scroll offsets `positions` (layoutSceneScrollOffsets), or takes them from the player if it drew them as
// they show, and adds them to `fills` unless they draw nothing.
void addScrollbars(const LayoutScene* scene, const LayoutSceneSlot* PR_NULLABLE slot,
        const PrLayoutScenePlayOptions& options, const PrLayoutScrollVec* positions, LayoutPlayer* player,
        RawArray<PrDrawSlotFill>& fills) {
    const LayoutSceneScrollbars& scrollbars =
        scene->scrollbars.data[slot != nullptr ? slot->scrollbars : scene->viewportScrollbars];
    if (scrollbars.container == kPaintScrollNone)
        return;
    PrLayoutVec extent = scene->canvasViewport;
    if (slot != nullptr)
        extent = slot->extent;
    PrLayoutRect inner = layoutRectAt(kLayoutVecZero, extent);
    const LayoutSceneContainer& container = scene->scrolls.data[scrollbars.container];
    PrLayoutScrollVec offset = positions[scrollbars.container];
    PrLayoutScrollbarState state = scrollbarState(options, scrollbars.node);
    uint64_t key = slot != nullptr ? slot->slot : scene->viewportSlot;
    uint64_t inputs = prHashBytes(&scrollbars, sizeof(scrollbars), 0x5c7b);
    inputs = prHashBytes(&inner, sizeof(inner), inputs);
    inputs = prHashBytes(&container.range, sizeof(container.range), inputs);
    inputs = prHashBytes(&container.portExtent, sizeof(container.portExtent), inputs);
    inputs = prHashBytes(&offset, sizeof(offset), inputs);
    inputs = prHashBytes(&state, sizeof(state), inputs);
    const PrDrawPicture* picture = keptPicture(player, key, inputs);
    if (picture == nullptr) {
        if (player->recorder == nullptr)
            player->recorder = prDrawRecorderCreate();
        prDrawRecorderBegin(player->recorder);
        drawScrollbars(player->recorder, scrollbars, inner, container, offset, state);
        picture = prDrawRecorderFinish(player->recorder);
        keepPicture(player, key, inputs, picture);
    }
    layoutPlayerKeep(player, picture);
    if (!prRectIsEmpty(prDrawPictureFacts(picture).bounds))
        fills.push(PrDrawSlotFill{.key = key, .play = {.picture = picture}});
}

// Returns `picture` under `transform`, as a picture that the player keeps while it plays the two.
const PrDrawPicture* transformed(LayoutPlayer* player, const PrDrawPicture* picture, PrAffine2 transform) {
    if (prAffine2IsIdentity(transform))
        return picture;
    uint64_t key = prDrawPictureId(picture);
    uint64_t inputs = prHashBytes(&transform, sizeof(transform), 0x7a2f);
    const PrDrawPicture* kept = keptPicture(player, key, inputs);
    if (kept == nullptr) {
        if (player->recorder == nullptr)
            player->recorder = prDrawRecorderCreate();
        prDrawRecorderBegin(player->recorder);
        prDrawPushTransform(player->recorder, PrDrawTransform{.affine = prDAffine2FromAffine2(transform)});
        prDrawEmbed(player->recorder, picture, PrDVec2{0, 0});
        prDrawPop(player->recorder);
        kept = prDrawRecorderFinish(player->recorder);
        keepPicture(player, key, inputs, kept);
    }
    return kept;
}

// Returns the sheets of the pages of a paginated scene whose paper its viewport shows at `offset`, scrolled by the
// viewport's offset (LayoutKeyKind_Sheets), under `transform`, with the viewport's scrollbars over them, from `player`
// if it drew them for those pages. Nothing plays between or around the sheets.
const PrDrawPicture* sheetsShown(const LayoutScene* scene, LayoutPlayer* player, PrLayoutVec offset,
        PrAffine2 transform) {
    PrLayoutRect shown = layoutRectAt(offset, scene->scrolls.data[0].portExtent);
    auto overlaps = [&](PrLayoutRect r) {
        return r.left < shown.right && shown.left < r.right && r.top < shown.bottom && shown.top < r.bottom;
    };
    uint32_t first = 0;
    while (first < scene->pages.count && !overlaps(scene->pages.data[first].paper))
        ++first;
    uint32_t last = first;
    while (last < scene->pages.count && overlaps(scene->pages.data[last].paper))
        ++last;
    // A sheet's picture is unique to it, so the sheets that show name the pages and the scene that they are of.
    uint64_t inputs = prHashBytes(&transform, sizeof(transform), (uint64_t(first) << 32) | last);
    for (uint32_t i = first; i < last; ++i)
        inputs = prHashMixKeys(inputs, prDrawPictureId(scene->pages.data[i].sheet));
    uint64_t key = layoutKey(LayoutKeyKind_Sheets, 0);
    const PrDrawPicture* kept = keptPicture(player, key, inputs);
    if (kept != nullptr)
        return kept;
    if (player->recorder == nullptr)
        player->recorder = prDrawRecorderCreate();
    PrDrawRecorder* recorder = player->recorder;
    prDrawRecorderBegin(recorder);
    prDrawPushTransform(recorder, PrDrawTransform{.affine = prDAffine2FromAffine2(transform)});
    const float far = kPrF32Infinity;
    prDrawPushScroll(recorder, layoutKey(LayoutKeyKind_Sheets, 0), PrRect{-far, -far, far, far});
    for (uint32_t i = first; i < last; ++i)
        prDrawEmbed(recorder, scene->pages.data[i].sheet, PrDVec2{0, 0});
    prDrawPop(recorder);
    if (scene->viewportScrollbars != kPaintScrollNone) {
        prDrawSlot(recorder, scene->viewportSlot, PrRect{
            0, 0, prLayoutUnitToPx(scene->canvasViewport.x), prLayoutUnitToPx(scene->canvasViewport.y),
        });
    }
    prDrawPop(recorder);
    kept = prDrawRecorderFinish(recorder);
    keepPicture(player, key, inputs, kept);
    return kept;
}

// Lets go of what the player keeps, and frees its storage.
void playerReset(LayoutPlayer* player) {
    for (uint32_t i = 0; i < 2; ++i) {
        for (const PrDrawPicture* picture : player->pictures[i])
            prDrawPictureRelease(picture);
        player->pictures[i].reset();
        player->arenas[i].reset();
    }
    for (const LayoutPlayerKept& k : player->kept)
        prDrawPictureRelease(k.picture);
    player->kept.reset();
    prDrawRecorderDestroy(player->recorder);
    player->recorder = nullptr;
}

// Returns the play of the scene's picture, as `options` say, with the containers played at `offsets` and the scroll
// containers at the scroll offsets `positions` (layoutSceneScrollOffsets), filling the viewport's scrollbars unless
// `content`, under the options' transform if `root`.
PrDrawPlay playPicture(const LayoutScene* scene, LayoutPlayer* player, const PrLayoutScenePlayOptions& options,
        const PrLayoutVec* offsets, const PrLayoutScrollVec* positions, bool content, bool root) {
    Arena& arena = layoutPlayerBegin(player);
    RawArray<PrDrawValue> values;
    addValues(scene, options, offsets, options.canvasFilled, values);
    RawArray<PrDrawSlotFill> fills;
    for (const LayoutSceneSlot& slot : scene->slots) {
        if (slot.kind == LayoutSlotKind_Scrollbars)
            addScrollbars(scene, &slot, options, positions, player, fills);
    }
    if (!content && scene->viewportScrollbars != kPaintScrollNone)
        addScrollbars(scene, nullptr, options, positions, player, fills);
    // The plays of embedded content come last, since they may be made by the same player.
    for (const LayoutSceneSlot& slot : scene->slots) {
        if (slot.kind != LayoutSlotKind_Embed || options.embed == nullptr)
            continue;
        PrDrawPlay filled{};
        if (options.embed(options.embedContext, slot.embed, slot.extent, &filled))
            fills.push(PrDrawSlotFill{.key = slot.slot, .play = filled});
    }
    const PrDrawPicture* picture = root ? transformed(player, scene->picture, options.transform) : scene->picture;
    layoutPlayerKeep(player, picture);
    PrDrawPlay play{
        .picture = picture,
        .values = arena.copy(values.data, values.count),
        .valueCount = values.count,
        .slotCount = fills.count,
        .slots = arena.copy(fills.data, fills.count),
    };
    values.reset();
    fills.reset();
    layoutPlayerFinish(player);
    return play;
}

// ---------------------------------------------------------------------------------------------------------------------
// Scrolling

// Returns the scroll container that is `scroll` or encloses it, skipping sticky boxes.
uint32_t scrollerOf(const LayoutScene* scene, uint32_t scroll) {
    while (scroll != kPaintScrollNone && scene->scrolls.data[scroll].kind != LayoutContainerKind_Scroll)
        scroll = scene->scrolls.data[scroll].parent;
    return scroll;
}

// Returns true if `geometry` holds `point`, in px.
bool geometryHolds(const PrDrawGeometry& g, PrDVec2 point) {
    PrVec2 at{float(point.x), float(point.y)};
    switch (g.kind) {
        case PrDrawGeometryKind_Rect: return prRectContains(g.rect, at);
        case PrDrawGeometryKind_CornerRect: return prCornerRectContains(g.cornerRect, at);
        case PrDrawGeometryKind_Path: return prPathContains(g.path, at, g.rule);
        default: return true;
    }
}

// Finds the container that a user's scroll at a point starts in, and whether the point is in the wheel region, by the
// scene's picture as a play gives its values. The scroll starts in the scroll container of the topmost region at the
// point, in painting order: what a run of pictures draws, the border box of a scroll container where it opens, the box
// of a layer, or a slot of embedded content, each tested through the clips around it, so the last one found is the
// topmost. A scroll container whose box takes no pointer lets the point through to what lies beneath, with what it
// holds, but for the boxes in it that take it (css-ui-4/#pointer-events-control). A point that meets nothing is in the
// viewport's container.
struct ScrollWalk {
    const LayoutScene* scene;
    const PrDrawValue* values;
    uint32_t valueCount;
    KeyIndex index;                 // `values` by key
    const PrLayoutSceneEffect* PR_NULLABLE effects;
    uint32_t count;
    const PrLayoutVec* offsets;     // by the scene's container
    uint32_t found;
    uint32_t slot;                  // the slot found, if the last found is one
    PrLayoutVec slotPoint;
    bool blocks;                    // a part of the wheel region holds the point
    bool covered;                   // positioned boxes from another container lie over what was found

    const PrDrawValue* PR_NULLABLE valueOf(uint64_t key) const {
        uint32_t at = index.find(key, [&](uint32_t i) { return values[i].key; });
        return at != kHashMissing ? &values[at] : nullptr;
    }

    // Returns true if what `facts` describe holds no region and no slot at `point`, in their space. Keyed layers that a
    // play moves leave the regions of the facts around them unknown.
    static bool misses(const PrDrawPictureFacts& facts, PrDVec2 point) {
        if ((facts.flags & PrDrawPictureFlag_KeyedLayers) != 0)
            return false;
        const PrRect& r = facts.regions;
        return !(point.x >= double(r.left) && point.x <= double(r.right) && point.y >= double(r.top) &&
            point.y <= double(r.bottom));
    }

    // Notes that the point is in the scene's container `scroll`.
    void foundIn(uint32_t scroll) {
        found = scroll;
        slot = kPaintScrollNone;
        covered = false;
    }

    // Visits `items` with `point` in their space, in the scroll container `scroll`, whose content takes the pointer if
    // `takes`.
    void walk(PrDrawItems items, PrDVec2 point, uint32_t scroll, bool takes) {
        const PrDrawPictureFlags read = PrDrawPictureFlag_Regions | PrDrawPictureFlag_Slots;
        for (PrDrawItem item : items) {
            // A scope whose regions and slots miss the point holds nothing that it finds.
            if (prDrawItemIsScope(item) && misses(prDrawItemFacts(item), point))
                continue;
            switch (prDrawItemKind(item)) {
                case PrDrawItemKind_Transform:
                    if ((prDrawItemFacts(item).flags & read) != 0)
                        walkMapped(prDrawItemChildren(item), prDrawItemTransform(item)->affine, point, scroll, takes);
                    break;
                case PrDrawItemKind_Clip: {
                    if ((prDrawItemFacts(item).flags & read) == 0)
                        break;
                    PrDrawClip clip = prDrawItemClip(item);
                    if (clip.target || geometryHolds(clip.geometry, point))
                        walk(prDrawItemChildren(item), point, scroll, takes);
                    break;
                }
                case PrDrawItemKind_Mark:
                    walk(prDrawItemChildren(item), point, scroll, takes);
                    break;
                case PrDrawItemKind_Scroll: {
                    if ((prDrawItemFacts(item).flags & read) == 0)
                        break;
                    uint64_t key = prDrawItemScroll(item)->key;
                    const PrDrawValue* value = valueOf(key);
                    PrDVec2 moved = point;
                    if (value != nullptr && (value->flags & PrDrawValueFlag_Scroll) != 0)
                        moved = PrDVec2{point.x + value->scroll.x, point.y + value->scroll.y};
                    uint32_t inner = scroll;
                    bool innerTakes = takes;
                    if (layoutKeyKind(key) == LayoutKeyKind_Container) {
                        uint32_t c = containerOf(scene, LayoutNodeIndex(key & 0xffffffffu));
                        if (c != kPaintScrollNone && scene->scrolls.data[c].kind == LayoutContainerKind_Scroll) {
                            inner = c;
                            innerTakes = scene->scrolls.data[c].hit;
                        } else {
                            innerTakes = true;
                        }
                    }
                    walk(prDrawItemChildren(item), moved, inner, innerTakes);
                    break;
                }
                case PrDrawItemKind_Layer:
                    if ((prDrawItemFacts(item).flags & read) != 0)
                        walkLayer(item, point, scroll, takes);
                    break;
                case PrDrawItemKind_Embed: {
                    const PrDrawItemEmbedDraw& embed = *prDrawItemEmbed(item);
                    PrDVec2 inside{point.x - embed.offset.x, point.y - embed.offset.y};
                    const PrDrawPictureFacts facts = prDrawPictureFacts(embed.picture);
                    if ((facts.flags & read) != 0 && !misses(facts, inside))
                        walk(prDrawPictureItems(embed.picture), inside, scroll, takes);
                    break;
                }
                case PrDrawItemKind_Slot: {
                    const PrDrawItemSlotDraw& s = *prDrawItemSlot(item);
                    if (!prRectContains(s.bounds, PrVec2{float(point.x), float(point.y)}))
                        break;
                    for (uint32_t i = 0; i < scene->slots.count; ++i) {
                        const LayoutSceneSlot& slotted = scene->slots.data[i];
                        if (slotted.slot != s.key || slotted.kind != LayoutSlotKind_Embed || !slotted.hit)
                            continue;
                        foundIn(scroll);
                        slot = i;
                        slotPoint = PrLayoutVec{
                            prLayoutUnitFromPxRoundDouble(point.x), prLayoutUnitFromPxRoundDouble(point.y),
                        };
                        break;
                    }
                    break;
                }
                case PrDrawItemKind_Region: {
                    if (!geometryHolds(prDrawItemGeometry(item), point))
                        break;
                    uint64_t tag = prDrawItemRegion(item);
                    switch (layoutTagKind(tag)) {
                        case LayoutTag_Drawn:
                            if (takes)
                                foundIn(scroll);
                            break;
                        case LayoutTag_Box: foundIn(containerOf(scene, layoutTagContainer(tag))); break;
                        case LayoutTag_Hit:
                        case LayoutTag_Taken: foundIn(scroll); break;
                        case LayoutTag_Region: blocks = true; break;
                        case LayoutTag_Raised:
                            if (slot != kPaintScrollNone || found != scroll)
                                covered = true;
                            break;
                        default: break;
                    }
                    break;
                }
                default:
                    break;
            }
        }
    }

    void walkMapped(PrDrawItems items, PrDAffine2 transform, PrDVec2 point, uint32_t scroll, bool takes) {
        PrDAffine2 inverse{};
        if (!prDAffine2Invert(transform, &inverse))
            return;
        PrDVec2 mapped{
            inverse.a * point.x + inverse.c * point.y + inverse.e, inverse.b * point.x + inverse.d * point.y + inverse.f,
        };
        walk(items, mapped, scroll, takes);
    }

    // Visits a layer: a keyed layer with the values that the play gives it. A plane that shows the back that it hides
    // takes no point. A projection need not be affine.
    void walkLayer(PrDrawItem item, PrDVec2 point, uint32_t scroll, bool takes) {
        const PrDrawLayer& layer = *prDrawItemLayer(item);
        const PrMatrix4* projection = layer.projection;
        const PrDrawValue* value = layer.key != 0 ? valueOf(layer.key) : nullptr;
        if (layoutKeyKind(layer.key) == LayoutKeyKind_Plane) {
            uint32_t at = layerOf(scene, PrLayoutNode(layer.key & 0xffffffffu));
            if (at != kHashMissing && planeValues(scene, scene->layers.data[at], effects, count, offsets).hidden)
                return;
        }
        if (value != nullptr && (value->flags & PrDrawValueFlag_Projection) != 0)
            projection = &value->projection;
        if (value != nullptr && (value->flags & PrDrawValueFlag_Transform) != 0) {
            PrDAffine2 inverse{};
            if (!prDAffine2Invert(value->transform.affine, &inverse))
                return;
            point = PrDVec2{
                inverse.a * point.x + inverse.c * point.y + inverse.e, inverse.b * point.x + inverse.d * point.y + inverse.f,
            };
        }
        if (projection != nullptr) {
            PrDMatrix4 map = prDMatrix4FromMatrix4(projection);
            PrDMatrix3 homography = layoutPlaneHomography(map, kLayoutVecZero);
            PrDMatrix3 inverse{};
            PrDVec2 mapped{};
            if (!prDMatrix3Invert(&homography, &inverse) || !prDMatrix3MapPoint(&inverse, point, &mapped))
                return;
            point = mapped;
        }
        if (layer.clip != nullptr && !layer.clip->target && !geometryHolds(layer.clip->geometry, point))
            return;
        walk(prDrawItemChildren(item), point, scroll, takes);
    }
};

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
        PrDrawRecorder* recorder = layoutRecorderBegin(tree->textures);
        PrDrawLayer group = prDrawLayerDefault();
        group.isolated = true;
        group.bounds = boxes.area;
        prDrawPushLayer(recorder, &group);
        layoutDrawRect(recorder, boxes.area, {.color = decoration.background, .edges = PrDrawEdges_Snapped});
        for (uint32_t i = layers.count; i-- > 0;)
            layoutBackgroundPaintLayer(tree->textures, &tree->styles->compounds, layers.layers[i], boxes, recorder);
        prDrawPop(recorder);
        runs.push(LayoutSceneCanvasRun{layoutRecorderFinish(tree->textures, recorder), false});
        return;
    }
    PrRect port{0, 0, prLayoutUnitToPx(viewport.x), prLayoutUnitToPx(viewport.y)};
    LayoutBackgroundBoxes fixedBoxes{.boxes = {port, port, port}, .area = port};
    // A layer fixed to the viewport needs a run of its own, because the run is played at another offset. A layer that
    // draws nothing gets no run.
    PrDrawRecorder* recorder = nullptr;
    bool fixedRun = false;
    bool drewRun = false;
    auto end = [&]() {
        if (recorder == nullptr)
            return;
        if (drewRun)
            runs.push(LayoutSceneCanvasRun{layoutRecorderFinish(tree->textures, recorder), fixedRun});
        else
            layoutRecorderDiscard(tree->textures, recorder);
        recorder = nullptr;
    };
    for (uint32_t i = layers.count; i-- > 0;) {
        const PrLayoutBackgroundLayer& layer = layers.layers[i];
        bool fixed = layer.attachment == PrLayoutBackgroundAttachment_Fixed;
        if (recorder == nullptr || fixed || fixedRun || !drewRun) {
            end();
            recorder = layoutRecorderBegin(tree->textures);
            fixedRun = fixed;
            drewRun = false;
        }
        drewRun = layoutBackgroundPaintLayer(tree->textures, &tree->styles->compounds, layer, fixed ? fixedBoxes : boxes,
            recorder) || drewRun;
    }
    end();
}

// Returns the tree's offsets for the scene's scroll containers (prLayoutSceneScrolls).
RawArray<PrLayoutSceneScroll> treeScrolls(const LayoutTree* tree, const LayoutScene* scene) {
    RawArray<PrLayoutSceneScroll> scrolls;
    const PrLayoutTree* t = static_cast<const PrLayoutTree*>(tree);
    const PrLayoutScene* s = static_cast<const PrLayoutScene*>(scene);
    scrolls.resize(prLayoutSceneScrolls(t, s, nullptr, 0));
    prLayoutSceneScrolls(t, s, scrolls.data, scrolls.count);
    return scrolls;
}

// Records the play of a tree's scene at the tree's scroll offsets into a new picture.
const PrDrawPicture* recordScene(LayoutTree* tree, const LayoutScene* scene, bool content) {
    RawArray<PrLayoutSceneScroll> scrolls = treeScrolls(tree, scene);
    PrLayoutScenePlayOptions options = prLayoutScenePlayOptionsDefault();
    options.scrolls = scrolls.data;
    options.scrollCount = scrolls.count;
    PrDrawRecorder* recorder = layoutRecorderBegin(tree->textures);
    layoutSceneRecord(scene, recorder, options, content);
    scrolls.reset();
    return layoutRecorderFinish(tree->textures, recorder);
}

// Returns a new scene with one reference and nothing in it.
PrLayoutScene* sceneCreate() {
    PrLayoutScene* scene = allocZeroed<PrLayoutScene>();
    scene->viewportScrollbars = kPaintScrollNone;
    scene->viewportSlot = layoutSlotKey(LayoutSlotKind_Scrollbars, kLayoutContainerViewport);
    scene->references.storeRelaxed(1);
    return scene;
}

// Adds the scene's first container, the viewport's content, which holds the root's layer.
void addViewport(LayoutScene* scene, const LayoutSceneContainer& viewport, Assembler& a) {
    scene->scrollIndex.insert(kLayoutContainerViewport, scene->scrolls.count);
    a.parents.push(kLayoutContainerOutside);
    scene->scrolls.push(viewport);
}

// Draws the roots other than the viewport's that need drawing again, last first, so that a root's drawing is ready
// before the painters that may draw it. A root's scene places its layers in place, with their own effects, and its
// drawing plays its scroll containers at the tree's offsets. Its own containing block does not scroll. A root needs
// drawing again if it has no drawing, if this paint recorded any of its layers again, or if a layout, a layer's effects
// or a window of a longer content changed since the last paint. The replaced nodes whose painters drew a root that is
// drawn again draw it again in this paint.
void drawRoots(LayoutTree* tree) {
    LayoutInputFlags reads = LayoutInputFlag_Layout | LayoutInputFlag_Effects | LayoutInputFlag_Scrolls;
    bool stale = (tree->paintedFor & reads) != 0;
    for (uint32_t i = tree->roots.count; i-- > 0;) {
        LayoutLaidRoot& root = tree->roots.data[i];
        if (root.fragment == nullptr || root.fragment->childCount == 0)
            continue;
        uint32_t recorded = tree->stats.layersRecorded;
        PrLayoutScene* scene = sceneCreate();
        const LayoutChild& top = root.fragment->children[0];
        Assembler a{.tree = tree, .cache = &tree->paint, .scene = scene};
        // What the root draws outside its containing block is the painter's to clip.
        PrLayoutUnit far = kLayoutClipUnbounded;
        addViewport(scene, LayoutSceneContainer{
            .node = kPrLayoutNodeNone,
            .id = kLayoutContainerViewport,
            .parent = kPaintScrollNone,
            .clip = PrLayoutRect{PrLayoutUnit{-far.raw}, PrLayoutUnit{-far.raw}, far, far},
            .portExtent = root.fragment->extent,
            .kind = LayoutContainerKind_Clip,
            .sticky = kPaintScrollNone,
        }, a);
        const LayoutPaintChunk* chunk = layoutPaintLayer(tree, tree->paint, root.node, top.fragment->node, top.fragment,
            LayoutPieceAt{kLayoutPieceNone, kLayoutPieceNone, kLayoutPieceNone}, false);
        a.add(*chunk, top.offset, kPaintScrollNone);
        a.top(chunk, top.offset);
        a.finish();
        if (!stale && root.drawing != nullptr && tree->stats.layersRecorded == recorded) {
            prLayoutSceneRelease(scene);
            continue;
        }
        prDrawPictureRelease(root.drawing);
        prLayoutSceneRelease(root.scene);
        root.drawing = recordScene(tree, scene, false);
        root.scene = scene;
        root.revision = ++tree->rootDrawings;
        for (uint32_t k = 0; k < tree->rootReaders.count; ++k) {
            if (tree->rootReaders.data[k].root == root.node)
                layoutTreeRepaintContent(tree, tree->rootReaders.data[k].replaced, tree->paint.paints - 1);
        }
    }
}

// Returns a scene of the tree's last layout, assembled from the chunks of `cache`, which records again what it cannot
// keep. Takes the canvas's runs of `previous` if they were drawn from what this scene's would be.
PrLayoutScene* assemble(LayoutTree* tree, LayoutPaintCache& cache, const LayoutScene* PR_NULLABLE previous) {
    PrLayoutScene* scene = sceneCreate();
    scene->pixelRatio = tree->styles->targetPixelRatio;
    scene->hostCanvasColor = prColorFromColor16(tree->canvasColor);
    scene->rootBackground = PrColor{0, 0, 0, 0};
    scene->viewportWheelEvents = tree->viewportWheelEvents;
    scene->dependentScrolls.append(tree->dependentScrolls.span());
    scene->scrollbarsWhileActive = tree->scrollbarsWhileActive;
    Assembler a{.tree = tree, .cache = &cache, .scene = scene};
    RawArray<const LayoutPaintChunk*> tops;
    RawArray<PrLayoutVec> topOffsets;
    const LayoutFragment* viewport = tree->fragment;
    const LayoutPaintChunk* rootChunk = nullptr;
    PrLayoutVec rootOffset = kLayoutVecZero;
    if (viewport != nullptr && viewport->childCount != 0) {
        const LayoutChild& root = viewport->children[0];
        PrLayoutRect canvas = viewport->overflow;
        scene->canvas = layoutRectUnion(canvas, layoutRectAt(root.offset, root.fragment->extent));
        uint32_t rootStyle = layoutTreeNode(tree, root.fragment->node).style;
        if (layoutColorStyle(tree->styles, rootStyle).visibility == PrLayoutVisibility_Visible) {
            scene->canvasDecoration = layoutDecorationStyle(tree->styles, rootStyle);
            // A background that blends draws its color in its group (canvasLayers).
            const LayoutBackground& layers =
                layoutBackgroundAt(&tree->styles->backgrounds, scene->canvasDecoration.backgroundLayers);
            if (!layers.blends)
                scene->rootBackground = prColorFromColor16(scene->canvasDecoration.background);
            scene->canvasLayersHash = layers.hash;
            scene->canvasBorder = layoutRectAt(root.offset, root.fragment->extent);
            scene->canvasViewport = viewport->extent;
            if (previous != nullptr && previous->canvasBorder == scene->canvasBorder &&
                    previous->canvas == scene->canvas && previous->canvasLayersHash == scene->canvasLayersHash &&
                    previous->canvasViewport == scene->canvasViewport &&
                    prMemEquals(&previous->canvasDecoration, &scene->canvasDecoration, sizeof(PrLayoutDecorationStyle))) {
                for (uint32_t i = 0; i < previous->canvasRuns.count; ++i) {
                    prDrawPictureRetain(previous->canvasRuns.data[i].picture);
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
        PrLayoutRect range = layoutScrollRange(portExtent, layoutViewportContent(tree, viewport));
        // The viewport of a paginated tree clips no page to its scrollport: what shows a page clips it to the page's
        // bleed area, as prLayoutTreePaintPage does, at any scroll offset.
        addViewport(scene, LayoutSceneContainer{
            .node = kPrLayoutNodeNone,
            .id = kLayoutContainerViewport,
            .parent = kPaintScrollNone,
            .clip = tree->pagination.box != nullptr ? viewport->overflow : port,
            .range = prLayoutScrollRangeFromRect(range),
            .shown = range,
            .portExtent = portExtent,
            .userAxes = layoutUserAxes(overflow),
            .chainAxes = layoutChainAxes(overflow),
            .kind = LayoutContainerKind_Scroll,
            .hit = true,
            .sticky = kPaintScrollNone,
        }, a);
        rootChunk = layoutPaintLayer(tree, cache, tree->root, root.fragment->node, root.fragment,
            LayoutPieceAt{kLayoutPieceNone, kLayoutPieceNone, kLayoutPieceNone}, true);
        a.add(*rootChunk, root.offset, kPaintScrollNone);
        rootOffset = root.offset;
        // Each box of the top layer is a layer of its own after the root's, in the viewport's content, or in the
        // viewport if the viewport does not scroll it (layoutRootScrolls). None of the root's effects applies to it.
        for (const LayoutTopLayerBox& box : tree->topLayer) {
            if (box.fragment == nullptr || box.fragment->childCount == 0)
                continue;
            const LayoutChild& top = box.fragment->children[0];
            const LayoutPaintChunk* chunk = layoutPaintLayer(tree, cache, tree->root, top.fragment->node, top.fragment,
                LayoutPieceAt{kLayoutPieceNone, kLayoutPieceNone, kLayoutPieceNone}, false);
            a.add(*chunk, top.offset, kPaintScrollNone);
            tops.push(chunk);
            topOffsets.push(top.offset);
        }
        for (uint32_t i = 0; tree->pagination.box != nullptr && i < tree->pages.count; ++i)
            scene->pages.push(LayoutScenePage{.box = tree->pages.data[i].box, .offset = tree->pages.data[i].offset});
    }
    a.top(rootChunk, rootOffset, tops.span(), topOffsets.span());
    a.finish();
    tops.reset();
    topOffsets.reset();
    return scene;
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
    // The recordings are kept while they wait for a texture, and made again once the cache moves to another device.
    if (layoutTexturesRefresh(tree->textures))
        layoutTreeForgetTextures(tree);
    if (layoutSceneIsCurrent(tree)) {
        tree->paintedFor = 0;
        layoutPaintReused(tree, tree->scene->layers.count);
        prLayoutSceneRetain(tree->scene);
        return tree->scene;
    }
    PR_PERF_SCOPE("layout.scene");
    tree->paintedFor = tree->pendingPaint;
    tree->pendingPaint = 0;
    layoutPaintBegin(tree);
    drawRoots(tree);
    bool canvasRepainted = tree->canvasRepainted;
    tree->canvasRepainted = false;
    PrLayoutScene* scene = assemble(tree, tree->paint, canvasRepainted ? nullptr : tree->scene);
    if (scene->pages.count != 0)
        buildSheets(tree, scene);
    layoutPaintSweep(tree->paint);
    prLayoutSceneRelease(tree->scene);
    prLayoutSceneRetain(scene);
    tree->scene = scene;
    tree->sceneFragment = tree->fragment;
    tree->sceneTopLayer.clear();
    for (const LayoutTopLayerBox& box : tree->topLayer)
        tree->sceneTopLayer.push(box.fragment);
    return scene;
}

PrDrawPlay layoutScenePlay(const LayoutScene* scene, LayoutPlayer* player, const PrLayoutScenePlayOptions& options,
        bool content) {
    if (scene->picture == nullptr)
        return PrDrawPlay{};
    // A container scrolls by whole target pixels, so that a scroll moves what it shows by whole pixels.
    RawArray<PrLayoutVec> offsets;
    RawArray<PrLayoutScrollVec> positions;
    layoutSceneScrollOffsets(scene, options.scrolls, options.scrollCount, scene->pixelRatio, offsets, &positions);
    if (!content && scene->pages.count == 0) {
        PrDrawPlay play = playPicture(scene, player, options, offsets.data, positions.data, false, true);
        offsets.reset();
        positions.reset();
        return play;
    }
    // The content of a paginated scene plays with the viewport unscrolled, over the canvas of each sheet's page.
    RawArray<PrLayoutSceneScroll> scrolls;
    for (uint32_t i = 0; i < options.scrollCount; ++i) {
        if (options.scrolls[i].node != kPrLayoutNodeNone)
            scrolls.push(options.scrolls[i]);
    }
    PrLayoutScenePlayOptions inner = options;
    inner.scrolls = scrolls.data;
    inner.scrollCount = scrolls.count;
    inner.canvasFilled = content ? options.canvasFilled : true;
    RawArray<PrLayoutVec> unscrolled;
    RawArray<PrLayoutScrollVec> unscrolledPositions;
    layoutSceneScrollOffsets(scene, scrolls.data, scrolls.count, scene->pixelRatio, unscrolled, &unscrolledPositions);
    PrDrawPlay play{};
    if (content) {
        play = playPicture(scene, player, inner, unscrolled.data, unscrolledPositions.data, true, true);
    } else {
        // A paginated scene shows each page on the paper of its sheet, with what it shows of its box and its content
        // clipped to its bleed area, as prLayoutTreePaintPage draws it. The sheets scroll with the viewport.
        Arena& arena = layoutPlayerBegin(player);
        RawArray<PrDrawSlotFill> fills;
        fills.push(PrDrawSlotFill{
            .key = kSheetsContent,
            .play = playPicture(scene, player, inner, unscrolled.data, unscrolledPositions.data, true, false),
        });
        if (scene->viewportScrollbars != kPaintScrollNone)
            addScrollbars(scene, nullptr, options, positions.data, player, fills);
        PrDrawValue scroll{
            .key = layoutKey(LayoutKeyKind_Sheets, 0),
            .flags = PrDrawValueFlag_Scroll,
            .scroll = layoutOffset(offsets.data[0]),
        };
        const PrDrawPicture* sheets = sheetsShown(scene, player, offsets.data[0], options.transform);
        layoutPlayerKeep(player, sheets);
        play = PrDrawPlay{
            .picture = sheets,
            .values = arena.copy(&scroll, 1),
            .valueCount = 1,
            .slotCount = fills.count,
            .slots = arena.copy(fills.data, fills.count),
        };
        fills.reset();
        layoutPlayerFinish(player);
    }
    scrolls.reset();
    unscrolled.reset();
    unscrolledPositions.reset();
    offsets.reset();
    positions.reset();
    return play;
}

void layoutSceneRecord(const LayoutScene* scene, PrDrawRecorder* recorder, const PrLayoutScenePlayOptions& options,
        bool content) {
    LayoutPlayer player{};
    PrDrawPlay play = layoutScenePlay(scene, &player, options, content);
    prDrawPlayRecord(recorder, &play);
    playerReset(&player);
}

bool layoutSceneVerify(LayoutTree* tree) {
    const LayoutScene* kept = tree->scene;
    if (kept == nullptr || kept->picture == nullptr || !layoutSceneIsCurrent(tree) || (tree->textures->cache != nullptr &&
            prTextureCacheGeneration(tree->textures->cache) != tree->textures->generation))
        return true;
    // The scene assembled from chunks recorded from nothing, which does not count as the paint's work.
    PrLayoutTreeStats stats = tree->stats;
    tree->textures->drawings.bypass = true;
    LayoutPaintCache fresh{.paints = tree->paint.paints, .fresh = true};
    PrLayoutScene* made = assemble(tree, fresh, nullptr);
    tree->textures->drawings.bypass = false;
    tree->stats = stats;
    bool same = made->pins.count == kept->pins.count && made->scrolls.count == kept->scrolls.count &&
        layoutPaintSamePicture(kept->picture, made->picture);
    for (uint32_t i = 0; same && i < made->pins.count; ++i) {
        const LayoutScenePin& x = made->pins.data[i];
        const LayoutScenePin& y = kept->pins.data[i];
        same = x.key == y.key && x.index == y.index && x.base == y.base && x.viewport == y.viewport;
    }
    prLayoutSceneRelease(made);
    layoutPaintCacheReset(fresh);
    return same;
}

void layoutSceneDestroy(LayoutScene* scene) {
    prDrawPictureRelease(scene->picture);
    for (const LayoutScenePage& page : scene->pages)
        prDrawPictureRelease(page.sheet);
    for (const LayoutSceneCanvasRun& run : scene->canvasRuns)
        prDrawPictureRelease(run.picture);
    scene->pins.reset();
    scene->pages.reset();
    scene->canvasRuns.reset();
    scene->layers.reset();
    scene->layerIndex.reset();
    scene->transforms.reset();
    scene->scrolls.reset();
    scene->scrollIndex.reset();
    scene->dependentScrolls.reset();
    scene->stickies.reset();
    scene->slots.reset();
    scene->scrollbars.reset();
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
            uint32_t at = layerOf(scene, track.node);
            if (at != kHashMissing && scene->layers.data[at].transform != kPaintScrollNone)
                reference = scene->transforms.data[scene->layers.data[at].transform].resolved.reference;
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
    // A sticky box's offset follows from those of the sticky boxes around it, up to its scroll container, which are
    // found first.
    RawArray<uint8_t> done;
    done.resize(scene->scrolls.count);
    prMemZero(done.data, done.count);
    auto stick = [&](auto& recurse, uint32_t i) -> void {
        const LayoutSceneContainer& s = scene->scrolls.data[i];
        if (done.data[i] != 0 || s.sticky == kPaintScrollNone)
            return;
        done.data[i] = 1;
        const LayoutSticky& sticky = scene->stickies.data[s.sticky];
        PrLayoutVec around = kLayoutVecZero;
        PrLayoutVec limitAround = kLayoutVecZero;
        uint32_t skipped = 0;
        uint32_t at = s.parent;
        for (; at != kPaintScrollNone && scene->scrolls.data[at].kind != LayoutContainerKind_Scroll;
                at = scene->scrolls.data[at].parent) {
            recurse(recurse, at);
            around = around - out.data[at];
            if (skipped++ >= sticky.limitSkips)
                limitAround = limitAround - out.data[at];
        }
        PrLayoutVec scroll = at != kPaintScrollNone ? out.data[at] : kLayoutVecZero;
        out.data[i] = kLayoutVecZero - layoutStickyShift(sticky, scroll, around, limitAround);
    };
    for (uint32_t i = 0; i < scene->scrolls.count; ++i)
        stick(stick, i);
    done.reset();
}

LayoutScrollHit layoutSceneScrollAt(const LayoutScene* scene, PrLayoutVec point,
        const PrLayoutSceneEffect* PR_NULLABLE effects, uint32_t count, const PrLayoutVec* offsets) {
    if (scene->layers.count == 0 || !layoutRectContains(scene->scrolls.data[0].clip, point))
        return LayoutScrollHit{kPaintScrollNone, kPaintScrollNone, kLayoutVecZero, false, false};
    // The picture as a play with the effects and the offsets gives it.
    PrLayoutScenePlayOptions options = prLayoutScenePlayOptionsDefault();
    options.effects = effects;
    options.effectCount = count;
    RawArray<PrDrawValue> values;
    addValues(scene, options, offsets, false, values);
    ScrollWalk walk{
        .scene = scene,
        .values = values.data,
        .valueCount = values.count,
        .effects = effects,
        .count = count,
        .offsets = offsets,
        .found = 0,
        .slot = kPaintScrollNone,
        .blocks = scene->viewportWheelEvents == PrLayoutWheelEvents_Blocking,
    };
    walk.index.rebuild(values.count, [&](uint32_t at) { return values.data[at].key; });
    walk.walk(prDrawPictureItems(scene->picture),
        PrDVec2{prLayoutUnitToPxDouble(point.x), prLayoutUnitToPxDouble(point.y)}, 0, true);
    walk.index.reset();
    values.reset();
    return LayoutScrollHit{
        scrollerOf(scene, walk.found != kPaintScrollNone ? walk.found : 0), walk.slot, walk.slotPoint, walk.blocks,
        walk.covered,
    };
}

uint32_t layoutSceneScrollNext(const LayoutScene* scene, uint32_t scroll) {
    // A container that no container holds, as a fixed box's is, is in the viewport, its containing block, so what it
    // cannot take goes to the viewport.
    uint32_t around = scene->scrolls.data[scroll].parent;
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

Arena& layoutPlayerBegin(LayoutPlayer* player) {
    // A play made outside any other keeps what the play before it named, and lets go of what the one before that did.
    if (player->depth++ == 0) {
        player->current ^= 1;
        ++player->plays;
        // What the player kept that no play since the one before last used goes.
        uint32_t kept = 0;
        for (const LayoutPlayerKept& k : player->kept) {
            if (k.played + 2 >= player->plays)
                player->kept.data[kept++] = k;
            else
                prDrawPictureRelease(k.picture);
        }
        player->kept.count = kept;
        for (const PrDrawPicture* picture : player->pictures[player->current])
            prDrawPictureRelease(picture);
        player->pictures[player->current].clear();
        player->arenas[player->current].clear();
    }
    return player->arenas[player->current];
}

void layoutPlayerKeep(LayoutPlayer* player, const PrDrawPicture* picture) {
    prDrawPictureRetain(picture);
    player->pictures[player->current].push(picture);
}

void layoutPlayerFinish(LayoutPlayer* player) {
    PR_ASSERT(player->depth != 0);
    --player->depth;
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
    options.transform = prAffine2Identity();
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

PrLayoutPlayer* prLayoutPlayerCreate(void) {
    return allocZeroed<PrLayoutPlayer>();
}

void prLayoutPlayerDestroy(PrLayoutPlayer* PR_NULLABLE player) {
    if (player == nullptr)
        return;
    PR_ASSERT(player->depth == 0);
    playerReset(player);
    prMemoryFree(player);
}

PrDrawPlay prLayoutScenePlay(const PrLayoutScene* scene, PrLayoutPlayer* player,
        const PrLayoutScenePlayOptions* PR_NULLABLE options) {
    PrLayoutScenePlayOptions played = options != nullptr ? *options : prLayoutScenePlayOptionsDefault();
    return layoutScenePlay(scene, player, played);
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
            out[count] = PrLayoutSceneEmbed{slot.embed, slot.node, slot.extent};
        }
        ++count;
    }
    return count;
}

uint32_t prLayoutSceneLayerCount(const PrLayoutScene* scene) {
    return scene->layers.count;
}

bool prLayoutSceneHasLayer(const PrLayoutScene* scene, PrLayoutNode node) {
    return layerOf(scene, node) != kHashMissing;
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

const PrDrawPicture* prLayoutTreePaint(PrLayoutTree* tree) {
    const PrLayoutScene* scene = layoutScene(tree);
    RawArray<PrLayoutSceneScroll> scrolls = treeScrolls(tree, scene);
    PrLayoutScenePlayOptions options = prLayoutScenePlayOptionsDefault();
    options.scrolls = scrolls.data;
    options.scrollCount = scrolls.count;
    PrDrawRecorder* recorder = layoutRecorderBegin(tree->textures);
    layoutSceneRecord(scene, recorder, options);
    scrolls.reset();
    prLayoutSceneRelease(scene);
    return layoutRecorderFinish(tree->textures, recorder);
}

void prLayoutNodeDraw(PrLayoutTree* tree, PrLayoutNode root, PrDrawRecorder* recorder) {
    LayoutNodeIndex index = layoutNodeIndex(tree, root);
    for (uint32_t i = 0; i < tree->roots.count; ++i) {
        const LayoutLaidRoot& laid = tree->roots.data[i];
        if (laid.node != index)
            continue;
        if (tree->painting != kPrLayoutNodeNone)
            tree->rootReaders.push(LayoutRootReader{tree->painting, index});
        tree->textures->drawings.drewRoot = true;
        if (laid.drawing != nullptr)
            prDrawEmbed(recorder, laid.drawing, PrDVec2{0, 0});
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
