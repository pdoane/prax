// Scenes: a tree's last layout painted into layers for a compositor, and played as plays of lib/draw (pr/draw_scene.h).

#pragma once

#include "pr/base.h"
#include "pr/draw.h"
#include "pr/draw_picture.h"
#include "pr/draw_play.h"
#include "pr/geom.h"
#include "pr/layout_animation.h"
#include "pr/layout_query.h"
#include "pr/layout_scrollbars.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Scenes

// The output of a paint, as layers for a compositor. Each layer has its effects (opacity, transform), its recording,
// and the scroll containers between it and its parent layer. Scroll container content is recorded unscrolled in nodes
// of its own, and a scene holds no scroll offsets: a player is given them, so a scroll records and assembles nothing. A
// scene is immutable, atomically reference counted and holds no references into its tree, so it can be played on
// another thread while the tree changes.
typedef struct PrLayoutScene PrLayoutScene;

// Paints the last layout into a scene, reusing cached recordings that are still valid. The caller owns the returned
// reference.
const PrLayoutScene* prLayoutTreeScene(PrLayoutTree* tree);

// Returns true if the tree's last scene shows its last layout: nothing that a scene reads changed since that scene was
// painted, so prLayoutTreeScene would return it as it is. Returns false if no scene was painted yet.
bool prLayoutTreeSceneIsCurrent(const PrLayoutTree* tree);

// Adds or releases a reference. The last release frees the scene.
void prLayoutSceneRetain(const PrLayoutScene* scene);
void prLayoutSceneRelease(const PrLayoutScene* PR_NULLABLE scene);

// ---------------------------------------------------------------------------------------------------------------------
// Playing

// Overrides a player applies to a layer's effects when playing a scene, as for a compositor-driven animation.
enum {
    PrLayoutSceneEffectFlag_Opacity = 1 << 0,
    PrLayoutSceneEffectFlag_Transform = 1 << 1,
};
typedef uint8_t PrLayoutSceneEffectFlags;

// An override for one layer, identified by its node.
typedef struct PrLayoutSceneEffect {
    PrLayoutNode node;
    PrLayoutSceneEffectFlags flags;
    float opacity;                  // with PrLayoutSceneEffectFlag_Opacity

    // With PrLayoutSceneEffectFlag_Transform: the layer's transform, resolved for its reference box and relative to its
    // origin (PrLayoutEffectStyle).
    PrMatrix4 transform;
} PrLayoutSceneEffect;

// A scroll container's offset: an element's, or the viewport's for kPrLayoutNodeNone.
typedef struct PrLayoutSceneScroll {
    PrLayoutNode node;
    PrLayoutScrollVec offset;
} PrLayoutSceneScroll;

// Writes to `out` the play that fills embed slot `embed` while a scene plays, for a content box of `extent`, in
// coordinates relative to the box's top left, and returns true, or returns false to leave the slot empty. The player
// clips the play to the content box. What the play names stays alive until the play that the player returns is done.
typedef bool (*PrLayoutEmbedFn)(void* PR_NULLABLE context, uint64_t embed, PrLayoutVec extent, PrDrawPlay* out);

// Options for prLayoutScenePlay.
typedef struct PrLayoutScenePlayOptions {
    const PrLayoutSceneEffect* PR_NULLABLE effects;   // overrides of the scene's own effects
    uint32_t effectCount;

    // The offsets of the scene's scroll containers, which the player clamps to their ranges. A container given none
    // plays unscrolled.
    const PrLayoutSceneScroll* PR_NULLABLE scrolls;
    uint32_t scrollCount;

    // Fills each embed slot, called with `embedContext`. Null leaves the slots empty.
    PrLayoutEmbedFn PR_NULLABLE embed;
    void* PR_NULLABLE embedContext;

    // How the scroll containers' scrollbars show: the states of those that the player is given, and the opacity of the
    // rest, which is 1 by default (PrLayoutScrollbarActivity).
    const PrLayoutScrollbarState* PR_NULLABLE scrollbars;
    uint32_t scrollbarCount;
    float scrollbarOpacity;

    // True if the application filled what lies beneath the scene with the scene's canvas color
    // (prLayoutSceneCanvasColor), as its render pass's clear does, so that the play draws no fill for the canvas. The
    // root's background images play over the canvas either way.
    bool canvasFilled;

    // The transform from the scene's px to the space that the play draws in, such as a scale by the pixel ratio of the
    // display that a window presents the play on.
    PrAffine2 transform;
} PrLayoutScenePlayOptions;

// Returns options with no overrides, no scroll offsets, empty embed slots and the identity transform.
PrLayoutScenePlayOptions prLayoutScenePlayOptionsDefault(void);

// Writes to `out`, up to `capacity`, the overrides that `tracks` give the scene's layers at `time`, with the scene's
// scroll containers at the offsets `scrolls` gives them as playing does (PrLayoutScenePlayOptions::scrolls), one for
// each layer that a track sets, and returns the number of such layers. The times of tracks that are not scrolled are on
// `time`'s timeline, and a scrolled track's timeline is at its container's offset; a track whose container the scene
// does not have sets nothing. A transform is sampled with the extent of its layer's reference box, as a compositor
// samples it, so that playing the scene with the overrides and offsets shows what a compositor's frame at `time` shows.
uint32_t prLayoutSceneSampleTracks(const PrLayoutScene* scene, const PrLayoutTrack* PR_NULLABLE tracks,
    uint32_t trackCount, double time, const PrLayoutSceneScroll* PR_NULLABLE scrolls, uint32_t scrollCount,
    PrLayoutSceneEffect* PR_NULLABLE out, uint32_t capacity);

// Makes the plays of scenes, and keeps what they name: the scenes' snapshots, the pictures of their scrollbars, and the
// values that they give the snapshots' nodes. A player is used by one thread at a time.
typedef struct PrLayoutPlayer PrLayoutPlayer;

// Creates a player, or frees one with what it keeps.
PrLayoutPlayer* prLayoutPlayerCreate(void);
void prLayoutPlayerDestroy(PrLayoutPlayer* PR_NULLABLE player);

// Returns the play of the scene, in pixels, as `options` say: its snapshot, with the values that the options give its
// nodes, and its slots filled. A null `options` means the defaults. What the play names stays alive until the player
// has made two more plays, other than the plays that fill slots while one is made, so that a host may draw a play while
// it makes the next one.
PrDrawPlay prLayoutScenePlay(const PrLayoutScene* scene, PrLayoutPlayer* player,
    const PrLayoutScenePlayOptions* PR_NULLABLE options);

// Returns the color that fills the scene's canvas beneath its content, straight alpha: the root's background color over
// the tree's canvas color (prLayoutTreeSetCanvasColor), source-over on encoded values as a target blends. Where
// something blends in the root, the root's background color is the page group's (compositing-1/#pagebackdrop), which
// the player draws, and the fill is the tree's canvas color alone. The fill covers the viewport. An application that
// owns the render pass may fill it with this color more cheaply than a draw can, as the pass's clear, and tells the
// player that it did (PrLayoutScenePlayOptions::canvasFilled).
PrColor16 prLayoutSceneCanvasColor(const PrLayoutScene* scene);

// ---------------------------------------------------------------------------------------------------------------------
// Contents

// An embed slot in a scene: a replaced element with PrLayoutContentKind_Embed content, and its content box size.
typedef struct PrLayoutSceneEmbed {
    uint64_t embed;
    PrLayoutNode node;
    PrLayoutVec extent;
} PrLayoutSceneEmbed;

// Writes up to `capacity` of the scene's embed slots to `out`, in paint order, and returns the total count.
uint32_t prLayoutSceneEmbeds(const PrLayoutScene* scene, PrLayoutSceneEmbed* PR_NULLABLE out, uint32_t capacity);

// prLayoutSceneLayerCount returns the number of layers in the scene, and prLayoutSceneHasLayer returns true if `node`
// has a layer.
uint32_t prLayoutSceneLayerCount(const PrLayoutScene* scene);
bool prLayoutSceneHasLayer(const PrLayoutScene* scene, PrLayoutNode node);

// Returns true if the scene has scroll container `node`, or the viewport for kPrLayoutNodeNone.
bool prLayoutSceneHasScroll(const PrLayoutScene* scene, PrLayoutNode node);

// Returns the scroll container that a user's scroll at `point`, in the scene's space, starts in, with its scroll
// containers at `scrolls` (prLayoutSceneScrolls), or kPrLayoutNodeNone for the viewport. It is the container of what is
// topmost at the point: the scrollport of a scroll container whose box takes the pointer, or what a container paints,
// within the bounds of each run of it, so that a point where a box paints nothing finds what lies beneath. Over a slot
// of embedded content, it is the container around the slot.
PrLayoutNode prLayoutSceneScrollerAt(const PrLayoutScene* scene, PrLayoutVec point,
    const PrLayoutSceneScroll* PR_NULLABLE scrolls, uint32_t count);

// Writes up to `capacity` of the tree's scroll offsets for the scroll containers of `scene`, a scene of the tree, to
// `out`, each clamped to its container's range, and returns the total count. A container whose node the tree no longer
// has is unscrolled.
uint32_t prLayoutSceneScrolls(const PrLayoutTree* tree, const PrLayoutScene* scene,
    PrLayoutSceneScroll* PR_NULLABLE out, uint32_t capacity);

// ---------------------------------------------------------------------------------------------------------------------
// Painting a tree directly

// Paints the last layout into a picture, in pixels, in CSS painting order (CSS2/#elaborate-stacking-contexts), and
// returns it with a reference for the caller. Equivalent to playing prLayoutTreeScene's scene with the tree's scroll
// offsets (prLayoutSceneScrolls).
const PrDrawPicture* prLayoutTreePaint(PrLayoutTree* tree);

// Records `root`, a root of the last layout other than the viewport's, into `recorder`, in pixels from the top left of
// its containing block, as an embed of the root's picture. A replaced element's painter calls it while the tree paints,
// to draw the root in its content. The root is drawn whole, in CSS painting order: the layers in it are drawn in place,
// with their own effects, and its scroll containers at the tree's offsets. Its embed slots are empty. The tree draws
// the replaced element again when the root's drawing changes. A paint draws each root before the replaced elements that
// may draw it: a root may draw only roots that come after it in the layout's roots.
void prLayoutNodeDraw(PrLayoutTree* tree, PrLayoutNode root, PrDrawRecorder* recorder);

// Returns the scene that the last paint drew `root` with, a root of the last layout other than the viewport's, for a
// compositor to present as a content of its own, in pixels from the top left of its containing block. The caller holds
// a reference, which it releases (prLayoutSceneRelease). Returns null for a root that no paint has drawn.
const PrLayoutScene* PR_NULLABLE prLayoutNodeScene(const PrLayoutTree* tree, PrLayoutNode root);

// Returns a number that changes each time a paint draws `root` again, a root of the last layout other than the
// viewport's, so that a client that shows the root's drawing (prLayoutNodeDraw) on its own draws it again only then.
// Returns 0 for a node that is no such root, or that no paint has drawn.
uint64_t prLayoutNodeDrawingRevision(const PrLayoutTree* tree, PrLayoutNode root);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
