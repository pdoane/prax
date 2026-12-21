// Scenes: the body of the root's chunk (layout_paint.h), whose content embeds the bodies of the layers in it where they
// paint, under the picture of the scene's own content, and played as that picture with the values that a player gives
// (pr/draw_play.h).
//
// A paint makes each chunk current, records again those that are not, and the chunks that embed a body that changed, up
// to the root's, and keeps every other picture as it is, so that what a renderer keeps of a picture holds.
//
// A scene refers to nothing in its tree and is immutable, so it can be played on another thread while the tree changes.
// It holds its picture, and what plays and a user's scroll read beside it: its layers, the containers whose content
// moves, its slots, and the pinned pictures that move against them. A play gives the keys of its picture the values of
// its offsets and effects (PrDrawValue), and fills the slots of embedded content and of scrollbars, so playing records
// nothing but scrollbars that it has not drawn as they show.

#pragma once

#include "pr/arena.h"
#include "pr/atomic.h"
#include "pr/draw_play.h"
#include "pr/hash_index.h"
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

// A layer of a scene: a box with a layer of its own, as its tree's last paint placed it. Each layer comes after the
// layer it is in, its parent.
struct LayoutSceneLayer {
    PrLayoutNode node;
    SceneLayerIndex parent;         // the layer it is in, or kPaintScrollNone for the root's and a top layer box's
    PrLayoutVec offset;             // its border box's top left, in its parent's space
    PrLayoutVec extent;             // the extent of its border box
    uint32_t transform;             // its entry in the scene's transforms, or kPaintScrollNone for the identity
    float opacity;

    // Something in the layer blends with what lies beneath it, so the layer's group is isolated
    // (compositing-1/#isolation). For the root's layer, the page group provides the isolation, and that group also
    // holds the root's background color (compositing-1/#pagebackdrop).
    bool isolates;

    bool effected;                  // the layer has resolved effects (layout_effects.h)

    // The layer has a group that holds its opacity apart from any plane, recorded opaque, which a play gives the
    // opacity of its key (layoutKey of LayoutKeyKind_Opacity). A plane holds the opacity of a layer that has no such
    // group, recorded opaque too.
    bool opacityScope;
};

// The transform of a layer whose box has a transform, or whose effects a compositor may animate, resolved for its
// reference box and with its parent's perspective. A compositor's matrix replaces the resolved matrix, and keeps the
// origin and the perspective.
struct LayoutSceneTransform {
    LayoutResolvedTransform resolved;
    uint32_t perspectiveScroll;     // the container whose offset moves the perspective origin, or kPaintScrollNone
    bool transformed;               // the matrix is not the identity
};

// A slot of a scene (LayoutPaintSlot): what fills it, the slot that the picture names, its box's node and the extent
// that it draws in.
struct LayoutSceneSlot {
    uint64_t embed;
    uint64_t slot;
    PrLayoutNode node;
    PrLayoutVec extent;
    LayoutSlotKind kind;
    bool hit;                       // embedded content: its element takes the pointer
    uint32_t scrollbars;            // scrollbars: their entry in the scene's scrollbars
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

// A container of a scene whose content moves: the viewport, first, a scroll container, or a sticky box. A container's
// content is moved back by the container's offset: the scroll offset that a player gives a scroll container, or a
// sticky box's sticky offset, negated, which follows from the offset of its scroll container. The viewport's clip is
// its scrollport, in the scene's space.
struct LayoutSceneContainer {
    PrLayoutNode node;              // kPrLayoutNodeNone for the viewport
    LayoutNodeIndex id;             // as layoutNodeContainer names it
    uint32_t parent;                // the container around it, or kPaintScrollNone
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
    LayoutContainerKind kind;       // no query names a sticky box
    bool hit;                       // a scroll container whose box takes the pointer (LayoutPaintContainer::hit)
    uint32_t sticky;                // its entry in the scene's stickies, or kPaintScrollNone if it never moves
};

// A picture pinned to the viewport or to its scrollport (LayoutPaintPinned), by its key: the container `index` of the
// scene that it moves against, and for a pin to the viewport, its recording's top left in the scene's space, `base`. A
// play gives a pin to the viewport `base` less the offsets of its container and those around it as its scroll, and a
// pin to its scrollport minus its container's offset.
struct LayoutScenePin {
    uint64_t key;
    PrLayoutVec base;
    uint32_t index;
    bool viewport;
};

// A run of the root's background layers over the canvas. A run either holds layers that scroll with the document, in
// the viewport's content space, or holds one layer fixed to the viewport, in the viewport's space.
struct LayoutSceneCanvasRun {
    const PrDrawPicture* picture;  // the scene holds a reference to it
    bool fixed;
};

// A page of a paginated tree's scene: its box, and the top left of its page box in the viewport's content space
// (PrLayoutPage).
struct LayoutScenePage {
    PrLayoutPageBox box;
    PrLayoutVec offset;
    PrLayoutRect paper;                     // its sheet's paper in the viewport's content

    // Its sheet, which the scene holds a reference to: its paper and box, and its bleed area, which shows the slot
    // kSheetsContent, filled with the picture played with the viewport unscrolled.
    const PrDrawPicture* PR_NULLABLE sheet;
};

// A scene. The viewport's scroll is its first container, which holds the root's layer. The layers of the boxes of the
// top layer follow the root's, each in the viewport's scroll or past the viewport (prLayoutTreeLayout).
struct LayoutScene {
    mutable Atomic<uint32_t> references; // changes behind const, as an immutable scene's holders come and go
    RawArray<LayoutSceneLayer> layers;   // the root's first, each layer after its parent, then the top layer's
    KeyIndex layerIndex;                 // `layers` by node
    KeyIndex bodyIndex;                  // `layers` by body
    RawArray<LayoutSceneTransform> transforms;
    RawArray<LayoutSceneContainer> scrolls;
    KeyIndex scrollIndex;                // `scrolls` by id
    RawArray<LayoutSticky> stickies;     // what decides the offsets of the sticky boxes
    RawArray<LayoutSceneSlot> slots;
    RawArray<LayoutSceneScrollbars> scrollbars;

    // The viewport's scrollbars, in the viewport's space, as its entry in `scrollbars`, or kPaintScrollNone if it shows
    // none that take room.
    uint32_t viewportScrollbars;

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

    // The scene's picture, which the scene holds a reference to, and the pinned pictures whose values a play gives. The
    // viewport's scrollbars are the slot `viewportSlot`. The carets are hidden (LayoutKeyKind_Caret) if `caretsHidden`.
    const PrDrawPicture* PR_NULLABLE picture;
    RawArray<LayoutScenePin> pins;
    uint64_t viewportSlot;
    bool caretsHidden;
};

// ---------------------------------------------------------------------------------------------------------------------
// Making and playing

// Returns true if layoutScene would return the previous paint's scene (prLayoutTreeSceneIsCurrent).
bool layoutSceneIsCurrent(const LayoutTree* tree);

// Returns a scene of the tree's last layout, with a reference for the caller. Returns the previous paint's scene again
// if nothing that a scene reads has changed since, and otherwise assembles a new scene, recording again what its paint
// cache cannot keep.
const PrLayoutScene* layoutScene(LayoutTree* tree);

// Returns the play of a scene as `options` say, made by `player`. A paginated scene shows its pages as sheets unless
// `content`, which plays its content alone, unscrolled by the viewport, as one page's print shows it in the page's
// clip.
struct LayoutPlayer;
PrDrawPlay layoutScenePlay(const LayoutScene* scene, LayoutPlayer* player, const PrLayoutScenePlayOptions& options,
    bool content = false);

// Records the play of a scene, as `options` say, into `recorder`.
void layoutSceneRecord(const LayoutScene* scene, PrDrawRecorder* recorder, const PrLayoutScenePlayOptions& options,
    bool content = false);

// Returns true if the picture of the tree's last scene, which paints keep from one to the next, holds what a paint from
// nothing makes of the tree. True if the tree's last scene is not current, or the tree has painted none.
bool layoutSceneVerify(LayoutTree* tree);

// Frees the scene.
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

// What a user's scroll at a point of a scene meets first: the container of the topmost picture, within the bounds of
// what it draws, scrollport, layer's box or slot at the point (ScrollWalk). If the scroll meets a slot, it also holds
// the slot and the point in the space of the slot's content box. Scroll that the slot's content cannot take goes to the
// container, and scroll that the container cannot take goes along the container's chain (layoutSceneScrollNext).
// `blocks` is true if the point is in the scene's wheel region, whatever is topmost there, or if the wheel waits over
// the whole viewport. `covered` is set where the bounds of positioned boxes painted after the scroll container or slot
// found lie over the point, from another container (LayoutTag_Raised): a box there may take the user's scroll, and only
// a hit test of the boxes knows.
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

// A picture that a player keeps from play to play, which it drew from what `inputs` hashes, under `key`: the scrollbars
// of a slot as they show, or a scene's picture under a transform.
struct LayoutPlayerKept {
    uint64_t key;
    uint64_t inputs;
    const PrDrawPicture* picture;
    uint32_t played;                // the play that last used it
};

// A player (PrLayoutPlayer): what the plays that it makes name, for the play in progress or the last one made outside
// any other, and for the play before it. A play names its pictures, and its values and slot fills, which `arenas` hold.
// `depth` counts the plays in progress, one inside another. The pictures that it draws keep their identity while they
// show the same, so that a renderer keeps what it made of them.
struct LayoutPlayer {
    Arena arenas[2];
    RawArray<const PrDrawPicture*> pictures[2];
    uint32_t current;
    uint32_t depth;
    PrDrawRecorder* PR_NULLABLE recorder;
    RawArray<LayoutPlayerKept> kept;
    uint32_t plays;
};

// Begins a play of the player, outermost or inside the one in progress. Returns the storage of its play.
Arena& layoutPlayerBegin(LayoutPlayer* player);

// Keeps a picture alive for as long as the play in progress.
void layoutPlayerKeep(LayoutPlayer* player, const PrDrawPicture* picture);

// Ends the play that layoutPlayerBegin began.
void layoutPlayerFinish(LayoutPlayer* player);

} // namespace pr_impl

// C opaque types
struct PrLayoutScene : pr_impl::LayoutScene {};
struct PrLayoutPlayer : pr_impl::LayoutPlayer {};

PR_ASSUME_NONNULL_END
