// Scenes: a paint's recordings assembled into layers, each with its effects and the scroll containers it is in, and
// played into draw lists.
//
// A scene refers to nothing in its tree and is immutable, so it can be played on another thread while the tree changes.
// Playing a scene embeds each layer's recording at the point where its parent's recording names it. A player may give
// effects that replace the scene's own, and gives the scroll offsets, because the scene holds none.
//
// A scene's containers form one tree across its layers. Each segment, layer and slot names the container that holds it.
// That container may be in a recording around its layer's recording, if a box out of flow escapes the containers
// between its holder and its placeholder. A layer's effects form one group around everything it holds. Each piece is
// placed in the group by its own chain of containers, from the scene's space or from the nearest layer with a
// transform, which holds every box out of flow in it.

#pragma once

#include "pr/atomic.h"
#include "pr/layout_scene.h"
#include "pr/raw_array.h"

#include "layout/src/layout_effects.h"
#include "layout/src/layout_paint.h"
#include "layout/src/layout_sticky.h"
#include "layout/src/layout_walk.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// ---------------------------------------------------------------------------------------------------------------------
// Scenes

// A layer of a scene, by its place among the scene's layers.
typedef uint32_t SceneLayerIndex;

// A layer of a scene: a box with a layer of its own, as its tree's last paint assembled it. A layer's subtree is the
// layers from it to `end`, with its children first among them. Each layer plays after the first `segmentsBefore`
// segments of its parent's recording.
struct LayoutSceneLayer {
    PrLayoutNode node;
    SceneLayerIndex end;            // past the last layer of its subtree
    SceneLayerIndex parent;         // the layer it is in, or kPaintScrollNone for the root's and a top layer box's
    uint32_t segmentsBefore;
    uint32_t order;                 // its order among the layers and slots that its parent's recording names
    uint32_t placement;             // the container it is in, or kPaintScrollNone for none, past the viewport
    PrLayoutVec offset;             // its border box's top left, in its parent's space
    PrLayoutVec extent;             // the extent of its border box
    uint32_t transform;             // its entry in the scene's transforms, or kPaintScrollNone for the identity
    uint32_t effects;               // its entry in the scene's effects, or kPaintScrollNone for none
    float opacity;

    // Something in the layer blends with what lies beneath it, so the layer's group is isolated
    // (compositing-1/#isolation). For the root's layer, the page group provides the isolation, and that group also
    // holds the root's background color (compositing-1/#pagebackdrop).
    bool isolates;

    // The layer's own border box is a target of the pointer (layoutHitFinds), so that a user's scroll over it starts in
    // the container that holds it, whatever its recording paints.
    bool hit;

    uint32_t segmentStart;          // the run of the scene's segments that are its recording
    uint32_t segmentCount;
    uint32_t scrollStart;           // the run of the scene's scroll containers that its recording holds
    uint32_t scrollCount;
    uint32_t slotStart;             // the run of the scene's slots that its recording names
    uint32_t slotCount;
    uint32_t regionStart;           // the run of the scene's wheel region that its recording holds
    uint32_t regionCount;
    uint32_t takenStart;            // the run of the scene's taken bounds that its recording holds
    uint32_t takenCount;
    uint32_t raisedStart;           // the run of the scene's raised bounds that its recording holds
    uint32_t raisedCount;
};

// The transform of a layer whose box has a transform, or whose effects a compositor may animate, resolved for its
// reference box and with its parent's perspective. A compositor's matrix replaces the resolved matrix, and keeps the
// origin and the perspective.
struct LayoutSceneTransform {
    LayoutResolvedTransform resolved;
    uint32_t perspectiveScroll;     // the container whose offset moves the perspective origin, or kPaintScrollNone
    bool transformed;               // the matrix is not the identity
};

// A slot of embedded content in a layer's recording: its id and node, its content box in its layer's space, the
// container that holds it, and the number of its layer's segments that play before it. The tree's caret is also a slot
// (LayoutPaintSlot), which no embed query reports.
struct LayoutSceneSlot {
    uint64_t embed;
    PrLayoutNode node;
    SceneLayerIndex layer;
    uint32_t scroll;                // kPaintScrollNone for none, past the viewport
    uint32_t segmentsBefore;
    uint32_t order;                 // its order among the layers and slots that its layer's recording names
    PrLayoutRect box;
    LayoutSlotKind kind;
    PrColor16 color;                // the bar of a caret
    uint32_t scrollbars;            // scrollbars: their entry in the scene's scrollbars
    bool clipped;                   // scrollbars: the box has a clip rectangle (clip), `clip`
    bool hit;                       // embedded content: its element takes the pointer (LayoutPaintSlot::hit)
    PrLayoutRect clip;
};

// A scroll container's scrollbars, as a scene draws them (LayoutSlotKind_Scrollbars). `container` is the scene's
// container whose scroll offset places their thumbs. They take `room` at the sides `gutters` of the box's inner border
// edge, and show along the axes `shown`. Its vertical scrollbar stands at the left if `left` is set, and at the right
// otherwise. `colors` are their parts' colors, by PrLayoutScrollbarColor.
struct LayoutSceneScrollbars {
    PrLayoutNode node;              // the container's node, or kPrLayoutNodeNone for the viewport's
    uint32_t container;
    PrLayoutUnit room;
    LayoutSideFlags gutters;
    PrLayoutScrollFlags shown;
    bool left;
    PrColor16 colors[PrLayoutScrollbarColor_Count];
};

// A part of a scene's wheel region (LayoutPaintRegion): a rectangle in its layer's space, and the container that holds
// it.
struct LayoutSceneRegion {
    PrLayoutRect rect;
    uint32_t scroll;                // kPaintScrollNone for none, past the viewport
};

// A container of a scene: a scroll container, a box that only clips, or a sticky box. Its clip is in the space of the
// layer whose recording holds it, or in the scene's space for the viewport. A container's content is that space moved
// back by the container's offset: the scroll offset that a player gives a scroll container, or a sticky box's sticky
// offset, negated, which follows from the offset of its scroll container.
struct LayoutSceneContainer {
    PrLayoutNode node;              // kPrLayoutNodeNone for the viewport
    uint32_t piece;                 // the piece of its box (LayoutContainerAt)
    uint32_t parent;                // the container it is in, in its layer or around it, or kPaintScrollNone
    SceneLayerIndex layer;          // the layer whose recording holds it, or kPaintScrollNone for the viewport
    uint32_t segment;               // the first of its layer's segments that holds its content
    uint32_t order;                 // its order among the layers and slots that its layer's recording names
    PrLayoutRect clip;

    // A scroll container's range of offsets, and the range of them over what it lays out. Along the axes `windowed`,
    // its content is a window of a longer content, which `range` reaches over, whose origin is at `base` in the longer
    // content (prLayoutNodeSetVirtualScroll). Along other axes, the ranges are the same and `base` is zero.
    PrLayoutScrollRange range;
    PrLayoutRect shown;
    PrLayoutScrollVec base;
    PrLayoutScrollFlags windowed;

    PrLayoutVec portExtent;
    PrLayoutScrollFlags userAxes;
    PrLayoutScrollFlags chainAxes;
    LayoutContainerKind kind;       // no query names a box that only clips, or a sticky box
    bool hit;                       // a scroll container whose box takes the pointer (LayoutPaintScroll::hit)
    uint32_t sticky;                // its entry in the scene's stickies, or kPaintScrollNone if it never moves

    // If `curved`, the corners of the clip, by PrRectCorner, whose curves it clips to. Otherwise its corners are
    // square. `box` is the entry of a scroll container's border box in the scene's boxes, or kPaintScrollNone for a box
    // that is its clip, with square corners (LayoutPaintScroll).
    bool curved;
    uint32_t box;
    PrCorner corners[PrRectCorner_Count];
};

// A run of a layer's recording, in its layer's space, and the container it is in.
struct LayoutSceneSegment {
    PrDrawList* list;               // frozen; the scene holds a reference to it
    uint32_t scroll;                // kPaintScrollNone for none, past the viewport
    PrLayoutVec offset;             // position of the list's space in its layer's space
    uint32_t pinned : 31;           // 1 + the index of its pinning in LayoutScene::pinned if it is pinned, or 0
    uint32_t outlines : 1;          // it holds only outlines (LayoutPaintRecording::outlines)
};

// The scene holds a segment for each run of each layer's recording.
PR_SIZE_AUDIT(LayoutSceneSegment, 24);

// A run of the root's background layers over the canvas. A run either holds layers that scroll with the document, in
// the viewport's content space, or holds one layer fixed to the viewport, in the viewport's space.
struct LayoutSceneCanvasRun {
    PrDrawList* list;               // frozen; the scene holds a reference to it
    bool fixed;
};

// A page of a paginated tree's scene: its box, and the top left of its page box in the viewport's content space
// (PrLayoutPage).
struct LayoutScenePage {
    PrLayoutPageBox box;
    PrLayoutVec offset;
};

// A scene. The viewport's scroll is its first scroll container, which holds the root's layer. The layers of the boxes
// of the top layer follow the root's subtree, each in the viewport's scroll or past the viewport (prLayoutTreeLayout).
struct LayoutScene {
    mutable Atomic<uint32_t> references; // changes behind const, as an immutable scene's holders come and go
    RawArray<LayoutSceneLayer> layers;   // the root's first, each layer before its subtree, then the top layer's
    RawArray<LayoutSceneTransform> transforms;
    RawArray<LayoutResolvedEffects> effects; // the resolved clip paths, masks, filters and blending of layers
    RawArray<LayoutSceneContainer> scrolls;
    RawArray<LayoutPaintBox> boxes;           // its containers' boxes that are not their clips
    RawArray<LayoutSticky> stickies;          // what decides the offsets of the sticky boxes
    RawArray<LayoutSceneSegment> segments;
    RawArray<LayoutPaintPinning> pinned;     // of the pinned segments; the scene holds a reference to each mask
    RawArray<LayoutSceneSlot> slots;         // each layer's run in painting order
    RawArray<LayoutSceneScrollbars> scrollbars;

    // The viewport's scrollbars, in the viewport's space, as its entry in `scrollbars`, or kPaintScrollNone if it shows
    // none that take room.
    uint32_t viewportScrollbars;
    RawArray<LayoutSceneRegion> regions;     // each layer's run

    // Each layer's runs of its recording's bounds (LayoutPaintRecording::taken and raised), by the index of their
    // segment among the layer's.
    RawArray<LayoutPaintBounds> taken;
    RawArray<LayoutPaintBounds> raised;

    // Whether a wheel anywhere over the viewport waits, as the tree's value was set (prLayoutTreeViewportWheelEvents).
    PrLayoutWheelEvents viewportWheelEvents;

    // The scroll containers that no compositor scrolls, as the tree's were set (prLayoutTreeSetDependentScrolls).
    RawArray<PrLayoutNode> dependentScrolls;

    // Whether the scrollbars show only while their container is active (prLayoutTreeScrollbarsWhileActive).
    bool scrollbarsWhileActive;

    PrLayoutRect canvas;            // in the viewport's content space

    // The canvas color that the host set, and the root's background color drawn over it, which is transparent if the
    // root's background blends, because its group then draws the color (canvasLayers). Content that blends in the
    // root's layer blends with the root's background color and not with the host's (compositing-1/#pagebackdrop), so
    // the color that fills the canvas depends on whether the root's layer plays in the page group
    // (prLayoutSceneCanvasColor).
    PrColor hostCanvasColor;
    PrColor rootBackground;

    float pixelRatio;              // the tree's target pixels per px, to which playing rounds scroll offsets
    bool caretHidden;              // true if the slots of the carets play nothing

    // The root's background layers over the canvas, from the bottom up, and what they were drawn from: the root's
    // decoration, the root's border box `canvasBorder`, and the viewport's extent `canvasViewport`. A new scene reuses
    // the runs of the previous scene if all of these are unchanged. The decoration names its background layers by an
    // index, and a later entry may reuse the index, so the layers' hash is compared as well.
    RawArray<LayoutSceneCanvasRun> canvasRuns;
    PrLayoutDecorationStyle canvasDecoration;
    uint32_t canvasLayersHash;
    PrLayoutRect canvasBorder;
    PrLayoutVec canvasViewport;

    // True if the viewport keeps room for its scrollbars, which its scrollport leaves out. The canvas reaches under
    // them.
    bool viewportGutters;

    // The pages of a paginated tree, which the scene shows as sheets down its viewport, or none for a continuous one.
    RawArray<LayoutScenePage> pages;
};

// ---------------------------------------------------------------------------------------------------------------------
// Making and playing

// Returns true if layoutScene would return the previous paint's scene (prLayoutTreeSceneIsCurrent).
bool layoutSceneIsCurrent(const LayoutTree* tree);

// Returns a scene of the tree's last layout, with a reference for the caller. Returns the previous paint's scene again
// if nothing that a scene reads has changed since, and otherwise assembles a new scene, recording again what its paint
// cache cannot keep.
const PrLayoutScene* layoutScene(LayoutTree* tree);

// Plays a scene into `list`, as `options` say. A paginated scene shows its pages as sheets unless `content`, which
// plays its content alone, as one page's print shows it in the page's clip.
void layoutScenePlay(const LayoutScene* scene, PrDrawList* list, const PrLayoutScenePlayOptions& options, bool content = false);

// Frees the scene and releases its recordings.
void layoutSceneDestroy(LayoutScene* scene);

// Appends to `out` the effects that `tracks` give the scene's layers at `time`, with its scroll containers at
// `scrolls`, one for each layer that a track sets, and returns the number of tracks that set a value. A scrolled
// track's timeline is at its container's offset, as layoutSceneScrollOffsets gives it, and a track whose container the
// scene does not have sets nothing. A transform is sampled with the extent of its layer's reference box. `offsets` is
// scratch that the call overwrites, which a caller that samples each frame keeps.
uint32_t layoutSceneSampleTracks(const LayoutScene* scene, const PrLayoutTrack* PR_NULLABLE tracks, uint32_t count,
    double time, const PrLayoutSceneScroll* PR_NULLABLE scrolls, uint32_t scrollCount, RawArray<PrLayoutVec>& offsets,
    RawArray<PrLayoutSceneEffect>& out);

// Returns the scroll container of the scene that presents `node`, or kPaintScrollNone.
uint32_t layoutSceneNodeScroll(const LayoutScene* scene, PrLayoutNode node);

// Sets `out`, indexed by the scene's containers, to the offset at which each container is played, and `positions`, if
// given, to each scroll container's scroll offset. A scroll container's offset is taken from `scrolls` and clamped to
// its range, or is zero if `scrolls` gives none. If `pixelRatio` is not zero, the offset is then rounded to whole
// target pixels at that ratio, half up. A window of a longer content plays at its offset less its base, within the
// range of what it lays out. A sticky box's offset follows from its scroll container's, and a box that only clips has
// none. The cost is proportional to the number of containers if `scrolls` follows the scene's order, as a tree's
// offsets do (prLayoutSceneScrolls), and to their product otherwise.
void layoutSceneScrollOffsets(const LayoutScene* scene, const PrLayoutSceneScroll* PR_NULLABLE scrolls, uint32_t count,
    float pixelRatio, RawArray<PrLayoutVec>& out, RawArray<PrLayoutScrollVec>* PR_NULLABLE positions = nullptr);

// What a user's scroll at a point of a scene meets first: the container of the topmost segment, within the bounds of
// what it draws, scrollport or slot at the point (ScrollFinder). If the scroll meets a slot, it also holds the slot and
// the point in the space of the slot's content box. Scroll that the slot's content cannot take goes to the container,
// and scroll that the container cannot take goes along the container's chain (layoutSceneScrollNext). `blocks` is true
// if the point is in the scene's wheel region, whatever is topmost there, or if the wheel waits over the whole
// viewport. `covered` is set where the bounds of positioned boxes painted after the scroll container or slot found lie
// over the point, from another container (LayoutPaintRecording::raised): a box there may take the user's scroll, and
// only a hit test of the boxes knows.
struct LayoutScrollHit {
    uint32_t scroll;                // kPaintScrollNone if the point is outside the scene
    uint32_t slot;                  // kPaintScrollNone if it meets no slot
    PrLayoutVec point;              // in the slot's content box's space
    bool blocks;
    bool covered;
};

// Returns what a user's scroll at `point` meets first. `point` is in the scene's space as played with `effects` and at
// `offsets` (layoutSceneScrollOffsets).
LayoutScrollHit layoutSceneScrollAt(const LayoutScene* scene, PrLayoutVec point,
    const PrLayoutSceneEffect* PR_NULLABLE effects, uint32_t count, const PrLayoutVec* offsets);

// Returns the scroll container that a user's scroll goes to from `scroll` once `scroll` takes what it can: the one
// around it in the scene, across its layers, or the viewport for a container that none holds, such as a fixed box's.
// Returns kPaintScrollNone past the viewport.
uint32_t layoutSceneScrollNext(const LayoutScene* scene, uint32_t scroll);

// Returns true if the container `scroll` of the scene is one that no compositor scrolls
// (prLayoutTreeSetDependentScrolls).
bool layoutSceneScrollDepends(const LayoutScene* scene, uint32_t scroll);

} // namespace pr_impl

// C opaque types
struct PrLayoutScene : pr_impl::LayoutScene {};

PR_ASSUME_NONNULL_END
