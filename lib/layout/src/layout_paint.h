// Painting: the recordings of the boxes that have layers of their own, as pictures of lib/draw, and the caches that
// hold them.
//
// CSS2 - https://drafts.csswg.org/css2/
// css-backgrounds-3 - https://drafts.csswg.org/css-backgrounds-3/
//
// A paint records each box that has a layer of its own into a picture, its content, in its own space and without its
// effects, in the walk's painting order (layout_walk.h). What it records in a container is inside the container's clip
// and a scroll scope of the container's key (prDrawPushScroll), so that a recording does not depend on scroll offsets.
// Beside what draws, a recording holds the regions that hit testing reads (prDrawRegion), the slots that a play fills,
// and the bodies of the layers in it, each where it paints. A layer's body is its plane and its effects around its
// content.
//
// Recordings are cached at three granularities, each keyed so that a change records again only what it reaches. A
// layer's recording is keyed by its node, and is reused while its fragment is the same, nothing it read has changed and
// the layers in it keep their bodies. A block subtree's recording for a phase is keyed by its fragment. A run of a wide
// box's children for a phase, or a run of a stacking context's list, is keyed by a node. Each part is a picture in its
// own space, of the content of the container that it begins in, which the recording around it embeds where the part
// lies. Every part is immutable: a recording made again embeds the parts that it reuses as they are.
//
// A recording names, beside its picture, what a scene and the recordings around it read of it (LayoutPaintNames).

#pragma once

#include "pr/draw.h"
#include "pr/draw_picture.h"
#include "pr/hash_index.h"
#include "pr/layout_query.h"
#include "pr/raw_array.h"

#include "layout/src/layout_background.h"
#include "layout/src/layout_effects.h"
#include "layout/src/layout_fragment.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct LayoutStyles;
struct LayoutTree;

// ---------------------------------------------------------------------------------------------------------------------
// Nodes

// The index that names no container or layer of a scene.
constexpr uint32_t kPaintScrollNone = 0xffffffffu;

// What a region of a scene's picture stands for, which its key holds (prDrawRegion) with a container
// (layoutNodeContainer) and a flag, so that a user's scroll finds what is under a point by the scene's picture
// (layoutSceneScrollAt).
enum {
    LayoutTag_None,
    LayoutTag_Drawn,    // what a run of pictures draws, which takes the pointer
    LayoutTag_Box,      // the border box of a scroll container that takes the pointer, where it opens
    LayoutTag_Hit,      // the border box of a layer's box that takes the pointer, beneath what it holds
    LayoutTag_Raised,   // the positioned boxes of the next pictures, which may take a scroll (LayoutScrollHit)
    LayoutTag_Taken,    // the boxes of the pictures before that take the pointer in a container that does not
    LayoutTag_Region,   // a part of the wheel region
};
typedef uint8_t LayoutTag;

// Returns a tag of `kind`, with its container and its flag, and the parts of a tag.
inline uint64_t layoutTag(LayoutTag kind, LayoutNodeIndex container = 0, bool flag = false) {
    return uint64_t(kind) << 56 | uint64_t(flag) << 55 | container;
}
inline LayoutTag layoutTagKind(uint64_t tag) {
    return LayoutTag(tag >> 56);
}
inline LayoutNodeIndex layoutTagContainer(uint64_t tag) {
    return LayoutNodeIndex(tag);
}
inline bool layoutTagFlag(uint64_t tag) {
    return (tag >> 55 & 1) != 0;
}

// What a key of a scene's picture names (layoutKey): a container's turns, whose offset a play gives as their scroll; a
// pinned picture, which a play moves against the containers around it; a layer's plane or the group of its effects that
// holds its opacity, which a compositor animates; the carets, which a play hides; the canvas's fill; or the sheets of a
// paginated scene.
enum {
    LayoutKeyKind_Container = 1,
    LayoutKeyKind_Pin,
    LayoutKeyKind_Plane,
    LayoutKeyKind_Opacity,
    LayoutKeyKind_Caret,
    LayoutKeyKind_Fill,             // the canvas's fill, which a play of a filled canvas leaves out
    LayoutKeyKind_Sheets,           // a paginated scene's sheets, which scroll by the viewport's offset
};
typedef uint8_t LayoutKeyKind;

// Returns the key of `kind` of `of`, which no other key of a scene's picture is.
inline uint64_t layoutKey(LayoutKeyKind kind, uint64_t of) {
    return uint64_t(kind) << 56 | (of & 0x00ffffffffffffffull);
}
inline LayoutKeyKind layoutKeyKind(uint64_t key) {
    return LayoutKeyKind(key >> 56);
}

// What a slot holds, which a scene draws as it plays: embedded content, or a scroll container's scrollbars, whose
// thumbs follow its scroll offset.
enum {
    LayoutSlotKind_Embed,
    LayoutSlotKind_Scrollbars,
};
typedef uint8_t LayoutSlotKind;

// Returns the slot that a play fills with embedded content `of`, or with the scrollbars of the box `of`.
inline uint64_t layoutSlotKey(LayoutSlotKind kind, uint64_t of) {
    uint64_t hash = (of ^ (uint64_t(kind) + 0x5107)) * 0x9e3779b97f4a7c15ull;
    hash ^= hash >> 29;
    return hash != 0 ? hash : 1;
}

// ---------------------------------------------------------------------------------------------------------------------
// Recordings

// A box of a list that a recording placed through a box outside the recording (LayoutPlacement). It holds the box's
// fragment, or for an inline box the fragment of its block container, and the recording holds a reference to that
// fragment. It also holds the box's offset in the recording's space and the container that the box paints in
// (layoutNodeContainer). The recording is current only while the box stays at that offset.
struct LayoutPaintPlaced {
    LayoutNodeIndex node;
    const LayoutFragment* fragment;
    PrLayoutVec offset;
    LayoutContainerAt container;
};

// A stacking context's list that a recording painted from, with the version the cache found
// (LayoutStackingList::version). The recording is current only while the list keeps that version.
struct LayoutPaintListed {
    LayoutNodeIndex context;
    uint32_t version;
};

// What a container of a recording or a scene does to its content.
enum {
    LayoutContainerKind_Scroll,     // a scroll container, which clips its content and moves it by its scroll offset
    LayoutContainerKind_Clip,       // a box that only clips its content
    LayoutContainerKind_Sticky,     // a sticky box, which moves itself and its content by its sticky offset
    LayoutContainerKind_Floats,     // a line-clamp container's floats, which it clips (kLayoutContainerFloats)
};
typedef uint8_t LayoutContainerKind;

// A scroll container or a sticky box in a recording's layer whose content the recording records, as plays, scrolls and
// queries read it: its container, and the scroll container or sticky box around it, or kLayoutContainerOutside for
// none. A scroll container whose box is visible and takes the pointer (layoutHitFinds) is where a user's scroll over
// its border box starts. A sticky box has no range, extents or axes.
struct LayoutPaintContainer {
    LayoutNodeIndex id;
    LayoutNodeIndex parent;
    LayoutContainerKind kind;
    bool hit;
    PrLayoutScrollFlags userAxes;
    PrLayoutScrollFlags chainAxes;
    PrLayoutRect range;
    PrLayoutVec portExtent;
};

// A box with a layer of its own whose body a recording embeds. It holds the box's fragment, or for an inline box its
// container's fragment with its opening part on the line `opening`, its border box's offset in the recording's space,
// the container whose content the recording embeds the body in, the layer's attach (LayoutPaintChunk::attach), and the
// body's id, or 0 for none. The recording is current only while the layer keeps that attach and that body.
struct LayoutPaintLayer {
    const LayoutFragment* fragment;
    LayoutNodeIndex node;
    LayoutPieceAt opening;
    PrLayoutVec offset;
    LayoutNodeIndex attach;
    uint64_t body;
};

// A slot that a recording holds, of the box `node`, with the extent of the box that it draws in: the content box of
// embedded content, whose id `embed` is, or the inner border edge of a scroll container, whose scrollbars it draws.
struct LayoutPaintSlot {
    uint64_t embed;
    LayoutNodeIndex node;
    PrLayoutVec extent;
    LayoutSlotKind kind;
    bool hit;                       // embedded content: its element takes the pointer
};

// A container whose scopes a recording holds without holding its box, such as one around its layer, with its clip in
// the recording's space. The recording is current only while the clip is where it was.
struct LayoutPaintAround {
    LayoutNodeIndex id;
    uint32_t piece;                 // the piece of its box (LayoutContainerAt)
    PrLayoutRect clip;
};

// The scrollbars of an overlay that a recording leaves to its layer, which play over all that the layer holds: the
// inner border edge of the box `node` in the recording's space, and if `clipped`, the box's clip rectangle there, which
// clips them too.
struct LayoutPaintOverlay {
    LayoutNodeIndex node;
    PrLayoutRect inner;
    bool clipped;
    PrLayoutRect clip;
};

// What a pinned picture stays fixed to while the containers around it scroll.
enum {
    LayoutPaintPin_None,         // nothing: the picture moves with what is around it, and is not pinned
    LayoutPaintPin_Viewport,     // the viewport: the picture is in the viewport's space, and no scroll moves it
    LayoutPaintPin_Scrollport,   // the scroll container whose content holds it, which its scroll leaves
};
typedef uint8_t LayoutPaintPin;

// A picture pinned to the viewport or to its scrollport that a recording holds, in a scroll scope of `key`, which a
// play gives the scroll that the picture ignores: the scroll container or sticky box that it moves against, and the top
// left of the recording's space where the picture is, `base`, in the recording's space.
struct LayoutPaintPinned {
    uint64_t key;
    PrLayoutVec base;
    LayoutNodeIndex container;
    LayoutPaintPin pin;
};

// What a recording names beside its picture, in its own space, in painting order: the containers whose content it
// records, the layers whose bodies it embeds, its slots, the stacking contexts' lists it painted from, which it is
// current only while they are, the containers whose scopes it holds without their boxes, the scrollbars of overlays
// that it leaves to its layer, and its pinned pictures. A part that a recording embeds adds what it names.
struct LayoutPaintNames {
    RawArray<LayoutPaintContainer> containers;
    RawArray<LayoutPaintLayer> layers;
    RawArray<LayoutPaintSlot> slots;
    RawArray<LayoutPaintListed> lists;
    RawArray<LayoutPaintAround> around;
    RawArray<LayoutPaintOverlay> overlays;
    RawArray<LayoutPaintPinned> pins;

    // Calls `fn` with each of its lists.
    template <typename Fn>
    void each(Fn fn) {
        fn(containers), fn(layers), fn(slots), fn(lists), fn(around), fn(overlays), fn(pins);
    }
};

// The recording of a box with a layer of its own (the root, or a stacking context with effects): a chunk. Its content
// holds the box's decoration and content in painting order, in its own space from the top-left corner of its border
// box, and the bodies of the boxes in it that have layers of their own. The content of an inline box holds its pieces,
// in its container's space from the container's border box. A chunk is reused while the fragment is the same, the lists
// it painted from are the same, the boxes it placed through boxes outside it are where they were, the containers whose
// scopes it holds without their boxes clip where they did, the layers in it keep their bodies and attaches, and nothing
// it read from its nodes has changed.
//
// Its body is the picture that the recording around it embeds: its plane and its effects, outermost first, around its
// content. Its content holds the content of its anchor: the nearest container around it that holds every container that
// its pieces are in and the attach of every layer in it, so that the scopes of a container between its anchor and its
// box clip its own pieces and leave those that escape that container. A chunk whose effects or transform place it in a
// frame of its own (`framed`) has its own place's container as its anchor, and holds its pieces that escape it in its
// content. Its attach, the container whose content the recording around it embeds its body in, is its own place's
// container if it is framed, and its anchor otherwise.
struct LayoutPaintChunk {
    LayoutNodeIndex node;
    LayoutPaintChunk* PR_NULLABLE next;  // the next chunk of the same node, for a box with a layer for each fragment
    LayoutNodeIndex layout;              // the root of the layout that it is in

    // Its content and its body, which it holds references to, and a hash of what made its body: its content, its
    // effects and its plane.
    const PrDrawPicture* PR_NULLABLE content;
    const PrDrawPicture* PR_NULLABLE body;
    uint64_t bodyInputs;

    LayoutPaintNames names;
    LayoutNodeIndex anchor;            // as its content holds it, kLayoutContainerOutside for none
    LayoutNodeIndex reach;             // the anchor that its pieces need, as its last recording found it
    LayoutNodeIndex attach;
    bool framed;                       // as its content was recorded
    bool takes;                        // the container of its box takes the pointer, which decides what in it takes it

    // The fragment of the box, or of an inline box's container, which the chunk holds a reference to.
    const LayoutFragment* PR_NULLABLE fragment;
    LayoutPieceAt opening;             // the line of an inline box's opening part
    RawArray<LayoutPaintPlaced> outer; // boxes placed through boxes outside it; each holds a fragment reference
    uint32_t recorded;                 // the paint that recorded it
    uint32_t painted;                  // the paint that last took it
    bool current;                      // the paint that last took it made it current, with its body
    bool root;                         // true for the root's chunk, whose background the canvas takes

    // The box's effects as resolved for the fragment `effectsFragment`, which it holds a reference to, and the groups
    // of its style that they read, `effectsStyle`, all but its effects group, or null for none, and the number of times
    // they were resolved, which tells their bodies apart.
    LayoutResolvedEffects* PR_NULLABLE effects;
    const LayoutFragment* PR_NULLABLE effectsFragment;
    PrLayoutStyle effectsStyle;
    uint32_t effectsResolved;

    // What the paint that last took it found: the box's transform, if one may apply to it (`planed`), and whether it is
    // other than the identity; whether its effects blend with what lies beneath it, which isolates the layer around it,
    // and whether a layer in it blends; and whether its body holds its opacity in a group of its own, apart from any
    // plane, recorded opaque, which a play gives the opacity of its key (layoutKey of LayoutKeyKind_Opacity).
    LayoutResolvedTransform transform;
    bool planed;
    bool transformed;
    bool blends;
    bool isolates;
    bool opacityScope;
};

// ---------------------------------------------------------------------------------------------------------------------
// Caches

// What a cached part of a recording holds: its picture, if it drew anything, and what it names. It is in its own space,
// from its top-left corner, wherever it lies, and holds the content of the container `anchor`, kLayoutContainerOutside
// for none. It is reused where it began: in the same chunk and in the same container.
struct LayoutPaintPart {
    const PrDrawPicture* PR_NULLABLE picture;  // which it holds a reference to
    LayoutPaintNames names;
    LayoutNodeIndex chunk;          // the node of its chunk
    LayoutNodeIndex entry;          // the container it began in
    bool entryTakes;                // whether that container takes the pointer, which decides what in it takes it
    LayoutNodeIndex anchor;
    uint32_t commands;              // number of commands it records, including embedded ones
    uint32_t recorded;              // the paint that recorded it
};

// The recording of a block subtree of a box with a layer of its own, for one phase of its painting. The chunk that
// holds the box reuses it. It is cached while the tree holds the subtree's fragment, and is valid while what it read is
// unchanged, under the same rule as a chunk, so that recording a chunk again records only the subtrees that changed.
struct LayoutPaintSub : LayoutPaintPart {
    const LayoutFragment* fragment; // which the recording holds a reference to
    uint8_t phase;
};

// The recording of a run of a box's children for one phase of its painting, or of a run of the boxes of a stacking
// context's list (layoutPhaseIsList). A box with many children, or a context with many boxes in its list, records them
// in runs, so that a change records again only the run that holds it. A run is keyed by the box's node rather than its
// fragment, so a layout that replaces the box's fragment reuses the runs whose children it reused. A run of a list is
// keyed by its first box, so inserting or removing a box changes only the runs around it. A run is in the space whose
// origin is the top-left corner of its first child or box, wherever the run lies.
struct LayoutPaintRun : LayoutPaintPart {
    LayoutNodeIndex node;           // the box, or the first box of a run of a list
    uint8_t phase;
    uint32_t index;                 // which run of the box's children, or 0

    // The children it recorded, each holding a reference to its fragment, and each offset from the first child. The run
    // is current while the box holds the same fragments at the same offsets from one another, and nothing they read has
    // changed.
    RawArray<LayoutChild> children;

    // The boxes of a list it recorded, each placed relative to the first and holding a reference to its fragment. The
    // run is current while all of the following hold: the list holds the same boxes with the same fragments, at the
    // same offsets from one another, in the container that the walk is in; the lists it painted from are the ones it
    // found; and nothing the boxes read has changed.
    RawArray<LayoutPaintPlaced> entries;
    uint32_t layouts;               // LayoutTree::layouts when it recorded the boxes
    uint32_t placed;                // LayoutCache::placed when it recorded them
};

// The storage that a recording works in (LayoutPaintCache::scratch).
struct LayoutPaintScratch;

// The recordings that paints reuse.
struct LayoutPaintCache {
    // The chunks, each allocated on its own, so that a chunk stays where it is while the recording of a chunk around it
    // makes others. `byNode` holds the first chunk of each node, or null.
    RawArray<LayoutPaintChunk*> chunks;
    RawArray<LayoutPaintChunk*> byNode;
    RawArray<LayoutPaintSub> subs;
    HashIndex subIndex;             // `subs` by fragment
    RawArray<LayoutPaintRun> runs;
    HashIndex runIndex;             // `runs` by node, phase and index

    // The storage that recordings work in, emptied, so that recording the same chunks again allocates nothing: one for
    // each recording in progress, the recording of a chunk inside another's taking one of its own. The cache owns it.
    RawArray<LayoutPaintScratch*> scratch;
    uint32_t paints;               // number of paints made, including the one in progress

    // A cache that records every part and keeps none, as a recording from nothing does (layoutPaintVerify).
    bool fresh;
};

// Forgets every recording of the tree's paints and the asks that they wait for, so that the next paint draws every
// image again from the tree's textures (LayoutTree::textures).
void layoutTreeForgetTextures(LayoutTree* tree);

// Forgets every recording of the tree's paints, so that the next paint records every box again.
void layoutTreeRepaint(LayoutTree* tree);

// Frees the memory that the cache holds.
void layoutPaintCacheReset(LayoutPaintCache& cache);

// Returns the border, padding and content boxes of `fragment`, styled by `box`, whose border box is `border` in the
// space that it paints in. A side in `sliced`, which a break slices (layoutFragmentSliced), has no border or padding.
LayoutBackgroundBoxes layoutBackgroundBoxes(const LayoutStyles* styles, const LayoutFragment* fragment,
    LayoutSideFlags sliced, const PrLayoutBoxStyle& box, PrRect border);

// Starts a paint: counts it, and resets the paint's work counts.
void layoutPaintBegin(LayoutTree* tree);

// Counts a paint that returned the previous paint's scene of `layers` layers, and so records nothing.
void layoutPaintReused(LayoutTree* tree, uint32_t layers);

// Returns the chunk of the box `node`, which has a layer of its own and whose fragment is `fragment`, in the layout of
// the root `layout`, made current by the running paint: recorded again unless it is current, with the chunks of the
// layers in it made current first, and with its body. For an inline box, the chunk is its container's, with the box's
// opening part on the line `opening`. `root` is true for the root's chunk. A box with a layer for each of its fragments
// has a chunk for each. A chunk that the running paint made current is returned as it is.
LayoutPaintChunk* layoutPaintLayer(LayoutTree* tree, LayoutPaintCache& cache, LayoutNodeIndex layout, LayoutNodeIndex node,
    const LayoutFragment* fragment, LayoutPieceAt opening, bool root);

// Returns the chunk of the box `node` with the fragment `fragment` and `opening`, as layoutPaintLayer takes them, that
// the cache's last paint made current, or null.
LayoutPaintChunk* PR_NULLABLE layoutPaintFind(const LayoutPaintCache& cache, LayoutNodeIndex node,
    const LayoutFragment* fragment, LayoutPieceAt opening);

// The values of a layer's plane: its opacity, whether a transform applies, and if one does, whether the plane shows the
// back that it hides, and whether its map is not affine, and the map and its affine form if it is.
struct LayoutPlaneValues {
    float opacity;
    bool transformed;
    bool hidden;
    bool projected;
    PrDAffine2 affine;
    PrDMatrix4 map;
};

// Returns the values of the plane of a layer whose transform is `resolved`, with `matrix` in place of its own matrix,
// or no transform if `matrix` is null, with its parent scrolled by `scroll` and with the opacity `opacity`.
LayoutPlaneValues layoutPlaneValues(const LayoutResolvedTransform& resolved, const PrMatrix4* PR_NULLABLE matrix,
    float opacity, PrLayoutVec scroll);

// The values of the keyed layer of a plane: a transform, or a projection, and the opacity of its layer, which is the
// layer's own if the plane holds it (`holds`), as it does for a layer with no effects, or if the plane is `projected`,
// since a projected layer's opacity applies where its plane lands.
struct LayoutPlaneNode {
    bool transformed;
    bool projected;
    PrDrawTransform transform;
    PrMatrix4 projection;
    float opacity;
};

// Returns the values of the keyed layer of a plane of the values `v`.
LayoutPlaneNode layoutPlaneNode(const LayoutPlaneValues& v, bool projected, bool holds);

// Frees the chunks that the running paint did not use, once it has used everything that it paints.
void layoutPaintSweep(LayoutPaintCache& cache);

// Drops the cache entries of the fragments that left the final tree in the tree's most recent layout
// (LayoutCache::retired).
void layoutPaintRetire(LayoutTree* tree);

// Drops the recordings of runs of the children of `node`, which is being freed.
void layoutPaintForget(LayoutTree* tree, LayoutNodeIndex node);

// Checks that each recording the cache would reuse holds what a recording from nothing holds. Returns the node of the
// first layer whose recording differs, or kPrLayoutNodeNone.
uint32_t layoutPaintVerify(LayoutTree* tree);

// Returns true if two pictures, either of which may be null, record the same drawing (prDrawPictureDump).
bool layoutPaintSamePicture(const PrDrawPicture* PR_NULLABLE a, const PrDrawPicture* PR_NULLABLE b);

// Returns the transform from the natural space of a replaced box's content, in pixels, to the space of its content box
// `box`, and sets `drawn` to the size that the natural space is drawn at, rounded to units. The transform fits the
// content to the box as `decoration` specifies (css-images-3/#the-object-fit, css-images-3/#the-object-position). The
// natural space has the content's natural size, and the box's size along an axis that has no natural size.
PrAffine2 layoutFitContent(const LayoutStyles* styles, const PrLayoutDecorationStyle& decoration,
    PrLayoutNaturalSize natural, PrLayoutRect box, PrLayoutVec* drawn);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
