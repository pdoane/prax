// The fragment builder's walk of a list: the state that builds share, the state of one build as it walks the commands,
// and the primitives through which the walk, groups, filters and kept records add instances, records, passes and layers
// to the frame (draw_fragment_frame.h).

#pragma once

#include "pr/atomic.h"
#include "pr/base.h"
#include "pr/draw.h"
#include "pr/draw_fragment.h"
#include "pr/draw_fragment_reference.h"
#include "pr/draw_glyph.h"
#include "pr/draw_projection.h"
#include "pr/draw_shared_atlas.h"
#include "pr/draw_transform.h"
#include "pr/geom.h"
#include "pr/hash_index.h"
#include "pr/path.h"
#include "pr/path_polyline.h"
#include "pr/path_sparse.h"
#include "pr/path_tessellator.h"
#include "pr/raw_array.h"
#include "pr/rect_pack.h"
#include "pr/vec.h"

#include "draw/backends/fragment/src/draw_fragment_frame.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// ---------------------------------------------------------------------------------------------------------------------
// State

// The tile sizes of sparse coverage: strips a few pixels high, whose coverage the builder computes, and square tiles,
// whose segments the shader integrates.
constexpr uint32_t kFragmentStripTile = 4;
constexpr uint32_t kFragmentSegmentTile = 16;

// A gradient's ramp for a color, which this build wrote into its frame.
struct FragmentCachedRamp {
    const PrDrawBrush* brush;
    PrColor color;
    uint32_t index;             // the ramp's index in the frame
};

// The state of the walk that an embedded list's records depend on, beside the list itself. Of the surface drawn into,
// the records depend on its box, which bounds what written pixels (prDrawListWritePixels) cover, on whether it belongs
// to a knockout group, and on whether the walk tracks what is drawn into it, which the kept records must then report
// (FragmentPreparedList::drawn). A layer's index is not part of the key: it names a different layer in each frame.
struct FragmentPreparedKey {
    PrAffine2 transform;
    PrIRect clipBox;
    PrRect clipRect;
    PrIRect surface;            // the box of the surface drawn into (fragmentTargetBox)
    float opacity;
    PrDrawComposite composite;
    PrDrawBlendMode blendMode;
    bool knockout;
    bool tracks;                // the walk tracks what is drawn into the surface (FragmentWalk::tracks)
    bool extended;              // the frame keeps colors outside [0, 1] (FragmentWalk::extended)
    uint64_t revision;          // of the textures that the list samples (prDrawListRevision)
};

// The records that a build made for an embedded list, kept for later builds that embed the same list in the same state,
// or in the same state moved by whole target pixels. Indices into the frame's arrays are local: values, paints and
// clips count from the list's first, and textures index `tables`.
struct FragmentPreparedList {
    uint64_t id;                        // the list's id, or zero for an entry that holds no list
    FragmentPreparedKey key;            // the state of the walk where the list was last embedded
    uint64_t build;                     // the build that last embedded the list
    uint64_t clears;                    // the atlas's clears when the records were made
    uint64_t pages;                     // the atlas pages that the records read, as a bit set
    PrIRect drawn;                      // the pixels that the records draw into
    bool whole;                         // true if the list lay inside the clip's box, so that nothing was culled or cut
    bool kept;                          // true if the records are kept; a list walked once holds only its key

    // True if the list's records are not kept: they are of kinds that are not kept, or a build embedded the list in two
    // states, as a glyph's list is embedded at each of its places.
    bool never;

    // The kept records, and the texture numbers that the instances and the paints name by index plus one: atlas pages,
    // and kept layers, which `keptTables` marks by index, as a bit set.
    RawArray<FragmentInstance> instances;
    RawArray<float> values;
    RawArray<FragmentPaint> paints;
    RawArray<FragmentClip> clips;
    RawArray<uint32_t> tables;
    uint32_t keptTables;
};

// What a kept layer's pixels depend on: the rendering of an area of a list into a layer (fragmentSourceTexture). The
// layer's transform follows from the area and the extent, and the layer draws source-over, at full opacity, clipped by
// its box alone.
struct FragmentKeptKey {
    uint64_t list;              // the list's id
    uint64_t revision;          // of the textures that the list samples (prDrawListRevision)
    PrRect area;
    PrUVec2 extent;
    bool precise;               // the layer holds half floats, as every layer of a frame for an RgbaF16 target does
    bool mipmapped;
};

// A layer that a frame keeps from build to build: the rendering of an area of a settled list (prDrawListIsSettled),
// which one build of the frame draws and its later builds read. A list's id names its commands and is never reused, and
// its revision names what the textures that it samples hold, so a kept layer is never invalidated: a list whose
// textures changed has another key. It is evicted after kKeptIdleBuilds builds of the frame without use, or least
// recently used first once the frame's kept layers hold more than the budget.
//
// A kept layer belongs to the frame that drew it, and no other frame finds it. A frame is prepared again only once the
// command buffer of its last build was submitted or cancelled, so each build reads only kept layers that a submitted
// command buffer drew, or that a cancelled one drew, which the build drops first (FragmentEnded). The frames of a
// renderer therefore never depend on the order in which their command buffers are submitted.
struct FragmentKeptLayer {
    FragmentKeptKey key;
    uint32_t texture;           // the layer's texture number, under which the device keeps the texture
    uint64_t used;              // the build that last drew or read the layer
    uint64_t texels;            // over every mip level
};

// A claim of a host's layer (drawSharedClaimLayer) that a build made: the revision that the layer held, and the one
// that the build raised it to.
struct FragmentClaim {
    uint64_t* drawn;
    uint64_t held;
    uint64_t claimed;
};

// What a frame learns of how the command buffer of its last build ended, through the function that the build registers
// on it (prGpuCommandsOnDone), which may run on the device's thread after the frame or the renderer is destroyed. The
// frame and the function each hold a reference, and the last release frees it. A cancellation rolls back the build's
// claims of host layers at once, and marks the cancellation, which the frame's next build reads to drop the kept layers
// that the cancelled build drew.
struct FragmentEnded {
    Atomic<uint32_t> references;
    Atomic<uint32_t> cancelled;
    RawArray<FragmentClaim> claims;     // written before the function is registered, and read only by it
};

// The clip of an instance that reads the clip in force where the list was embedded.
constexpr uint32_t kFragmentOuterClip = 0xffffffffu;

// The side of the square in which an atlas's boxes are placed. An atlas's texture is as large as its boxes need.
constexpr uint32_t kFragmentAtlasSize = 2048;

// The state that builds share: the textures, and scratch memory.
struct Fragment {
    // The kept records of embedded lists in a table of a power of two entries, by the hash of each list's id. A list
    // takes the entry of another list whose hash it shares. The table grows when a build embeds more than a quarter of
    // its entries. The frames of the renderer share the table, but records that read kept layers hold only for the
    // frame that keeps those layers (preparedHolds), so two frames that embed such a list each walk it.
    RawArray<FragmentPreparedList> prepared;
    bool targetReads;                   // the device reads the target (PrGpuFeatureFlag_TargetReads)
    bool border;                        // the device's samplers read transparency past an edge (BorderAddress)
    bool slots;                         // the device reaches textures through slots (fragmentDeviceHasSlots)
    uint32_t embedded;                  // the lists that the build in progress embedded
    PrRectPack* boxes;                  // scratch: the boxes of an atlas as fragmentShareLayers packs them

    // The reference paths that the renderer takes in place of its optimizations (pr/draw_fragment_reference.h).
    PrDrawFragmentReferenceFlags reference;

    PrDrawFragmentPaths paths;
    uint32_t atlasSize;
    PrDrawGlyphCache* lists;
    PrPathTessellator* tessellator;
    PrPathSparseRasterizer* sparse;
    PrPathPolyline polyline;
    PrDrawAtlas* atlas;
    RawArray<uint32_t> pageTextures;       // the texture of each atlas page
    RawArray<uint32_t> cursors;            // the position of each cell's next segment as a map's grid fills
    uint32_t pagesCreated;                 // number of atlas pages whose textures the host has
    uint64_t build;
    uint32_t nextTexture;
    RawArray<FragmentCachedRamp> ramps; // this build's ramps; the list's brushes stay put until the build ends
    HashIndex rampIndex;                // `ramps`, by the inputs that decide their colors
    HashIndex tableIndex;               // this build's texture table, by its entries
    KeyIndex layerIndex;                // this build's layers, by their textures
    PrPath* shape;
    PrPath* region;
    PrPathPolyline centerline;
    PrPathPolyline fill;                    // a stroke's outlines (prDrawLowerStroke)
    PrPathPolyline aligned;
    PrPathPolyline strokeRegion;
    PrPathPolyline combined;
    PrPathPolyline cut;
    PrPathPolyline landed;                  // where a projected group's layer lands (prDrawProjectionQuad)

    uint64_t sourceBudget;                  // the most texels that a frame's kept layers may hold
    RawArray<uint32_t> evictable;           // scratch: the kept layers that a build may evict, by their index

    // For each atlas page, the frames whose last build read it. Such a page keeps its texels until those frames are
    // prepared again, since their command buffers may not have run yet, and an upload into the page lands ahead of the
    // next submission of any command buffer.
    RawArray<uint32_t> pageReaders;
};

// The storage that one frame's arrays point into, and what the frame keeps from one build to the next.
struct FragmentFrameStorage {
    RawArray<FragmentInstance> instances;
    RawArray<float> values;
    RawArray<uint8_t> coverage;
    RawArray<float> tileData;
    RawArray<FragmentPaint> paints;
    RawArray<FragmentClip> clips;
    RawArray<uint32_t> clipShapes;
    RawArray<FragmentClipShape> shapes;
    RawArray<FragmentPiece> pieces;
    RawArray<FragmentMap> maps;
    RawArray<float> mapData;
    RawArray<uint32_t> mapIndices;
    RawArray<PrColor16> rampTables;
    RawArray<uint32_t> rampCells;
    RawArray<PrDrawRampPiece> rampPieces;
    RawArray<PrColor16> rampColors;
    RawArray<FragmentTexture> textures;
    RawArray<PrGpuTexture> hostTextures;
    RawArray<FragmentYcbcr> ycbcrs;
    RawArray<FragmentPlane> planes;
    RawArray<FragmentLayer> layers;
    RawArray<FragmentAtlas> atlases;
    RawArray<FragmentPass> passes;
    RawArray<FragmentFilter> filters;
    RawArray<float> filterData;
    RawArray<FragmentTextureRequest> requests;

    // While the build walks the list: the pass of each instance, by instance, and the passes in the order that they
    // closed. Ordering the passes then sorts the instances and the passes into `sorted` and `ordered`, which swap with
    // `instances` and `passes`.
    RawArray<uint32_t> instancePasses;
    RawArray<uint32_t> closed;
    RawArray<FragmentInstance> sorted;
    RawArray<FragmentPass> ordered;

    uint32_t pathFills;                      // number of paths whose coverage the build prepared
    uint32_t hiddenInstances;                // instances that fragmentTrimHidden left out
    uint32_t cutInstances;                   // instances that fragmentTrimHidden cut
    uint32_t beneath;                        // the layer beneath the target, as its index plus one, or zero
    uint32_t listSplits;                     // the points at which a read of a layer's partial contents splits the list

    // The frame's kept layers (FragmentKeptLayer), by the hash of each key and by texture number, and the texels that
    // they hold.
    RawArray<FragmentKeptLayer> kept;
    HashIndex keptIndex;
    KeyIndex keptTextures;
    uint64_t keptTexels;

    // The texture numbers of the kept layers that the last build drew, which a cancellation of its command buffer
    // drops, and those of the kept layers that the build evicted or dropped, which the device frees.
    RawArray<uint32_t> keptDrawnTextures;
    RawArray<uint32_t> releases;

    RawArray<bool> pagesRead;           // by atlas page: true if the last build read the page
    FragmentEnded* PR_NULLABLE ended;   // how the command buffer of the last build ended, or null if nothing asks
    RawArray<FragmentClaim> claims;     // the claims of host layers that the build in progress made

    // What the build did with kept layers (PrDrawStats): the layers that it read without drawing them and their pixels,
    // and the layers that it drew to be kept.
    uint32_t keptReads;
    uint64_t keptReadPixels;
    uint32_t keptDrawn;
};

// The most pieces that fragmentTrimHidden cuts an instance into.
constexpr uint32_t kFragmentTrimMaxPieces = 4;

// An instance that fragmentTrimHidden leaves out, with no pieces, or cuts to its pieces.
struct FragmentTrimChange {
    uint32_t instance;          // its index in the frame's instances
    uint32_t count;
    PrIRect pieces[kFragmentTrimMaxPieces];
};

// Instances of one class that fragmentOrderClasses gathers into a run: the first and the last of them, by their place
// in the pass, and the bounds of their pixels. Each instance of the run names the next one. On a device of slots,
// `textures` holds what they read, which one draw binds.
struct FragmentClassRun {
    FragmentClass instanceClass;
    PrIRect bounds;
    uint32_t first;
    uint32_t last;
    FragmentSlotTextures textures;
};

// The clips in force. They are the intersection of the rectangle clips, in target pixels, and the pixels that it
// touches; the rounded or turned rectangles, which are the walk's clip shapes from `first`; and a mask layer of the
// clips that are neither.
struct FragmentWalkClip {
    PrIRect box;
    PrRect rect;
    uint32_t first;
    uint32_t count;
    uint32_t mask;              // the mask layer's texture, or zero for none
    uint32_t record;            // the clip record's index plus one, once an instance needs it
    bool whole;                 // true if it lets through everything drawn into it, with no record
};

// A group as the walk goes through it. A group with an effect draws into its layer.
struct FragmentGroupFrame {
    uint32_t layer;             // the layer's index plus one, or zero if it has none
    PrDrawComposite composite;
    PrDrawBlendMode blendMode;
    const PrDrawGroup* group;
    PrDrawTransform transform;  // the transform at the push; if local, its space to its layer's pixels
    uint32_t under;             // the layer that it draws over, which a filter's backdrop reads, or zero

    // A filter computes in the group's space. A group whose transform rotates or skews that space draws into a layer in
    // its own space, of equal scale on both axes, at the device's resolution.
    bool local;

    PrMatrix3 toDevice;        // its layer's pixels to target pixels: the identity for a layer that is not local
    PrAffine2 toLocal;         // local: the group's space to its layer's pixels

    // A projected group (PrDrawGroup::projection) is local, and its layer holds its plane at the projection's scale.
    // `under` is then the layer that it draws over, resampled into its plane, once its backdrop or filter reads it.
    bool projected;
    PrDrawProjection projection;

    // `beneath` is the layer that the group draws over, and `seen` is what lies beneath the group resampled into its
    // layer through `toDevice`, each as a layer index plus one. `seen` is made the first time a backdrop inside the
    // group reads through it, which happens only if the group is not a backdrop root (prDrawGroupIsBackdropRoot).
    uint32_t beneath;
    uint32_t seen;

    // A group with a layer of the host's (PrDrawGroup::layer) is local, and its layer is the host's texture in its own
    // texels. `drawn` is the revision that the texture held when the walk claimed the group's contents
    // (drawSharedClaimLayer).
    bool host;
    uint64_t drawn;

    bool hidden;                // its contents draw nothing that shows (pushHiddenGroup)
};

// A texture that reads as one layer over another, or over a color. It serves as a filter's input if the list's layer
// lies over what lies beneath the target. It has a texture number of its own, which the table resolves.
struct FragmentStacked {
    uint32_t texture;
    uint32_t top;               // the layer's texture
    uint32_t under;             // the texture beneath it, or zero for the color
    PrColor16 color;            // premultiplied
    PrIVec2 shift;              // how far the layer reads moved from its place, in whole target pixels
};

// A blur's kernel that the frame's filter data holds (blurKernel).
struct FragmentBlurKernel {
    float sigma;
    uint32_t data;
    uint32_t count;
};

// The state of one build as it walks the commands.
struct FragmentWalk {
    Fragment* f;
    FragmentFrameStorage* b;

    // The number of glyphs drawn so far whose pictures are valid for this build only (prDrawGlyphCacheList). The walk
    // keeps nothing that drew such a glyph, because a later build may draw it differently.
    uint32_t perUseGlyphs;

    PrIRect target;
    bool extended;              // true if the target keeps colors outside [0, 1]
    RawArray<PrDrawTransform> transforms;
    RawArray<FragmentWalkClip> clips; // innermost last
    RawArray<uint32_t> clipShapes;    // the clips' shapes, each an index into the frame's shapes
    RawArray<float> opacities;        // the product of the opacities of groups without layers, innermost last
    RawArray<uint32_t> layers;        // the layers drawn into, as indices plus one, innermost last; zero is the target
    RawArray<bool> knockouts;         // true for each of `layers` that belongs to a knockout group

    // For each of `layers`, true if the walk keeps the bounds of what has been drawn into it so far in `drawn`. Only
    // the list's own layer and projected groups' layers need them.
    RawArray<bool> tracks;
    RawArray<PrIRect> drawn;
    RawArray<FragmentGroupFrame> groups;
    RawArray<uint32_t> passes;  // the open pass of each of `layers`, as its index in the frame's passes
    PrDrawComposite composite;  // the operator that the records being made composite by
    PrDrawBlendMode blendMode;

    // The painting command being drawn, whose bounds hold what of its paint can show, or null outside one.
    const PrDrawCommand* PR_NULLABLE painting;

    const PrDrawBeneath* PR_NULLABLE beneath; // what lies beneath the target, or null for transparency

    // The layer that the list draws into, as its index plus one, or zero for the target. That layer is entered first
    // and stays entered while the list draws, so its entry in `drawn` is the second.
    uint32_t root;

    // On a device that cannot read its target, the batch of instances that read the destination from the snapshot that
    // the copy pass `snapshotCopy` (its index plus one, or zero for none) takes, and the pixels that each covers.
    uint32_t snapshotCopy;
    RawArray<PrIRect> snapshotRects;
    RawArray<FragmentBlurKernel> kernels; // the blur kernels in the frame's filter data
    const PrDrawList* PR_NULLABLE list;   // the list whose commands the walk is in, or null
    bool single;                          // true while the layers entered hold one channel (FragmentLayer::single)
    RawArray<FragmentStacked> stacked;
    RawArray<PrColor> rampColors;  // a ramp's colors before they are recorded
};

// Returns the clips in force.
inline const FragmentWalkClip& fragmentClipOf(const FragmentWalk& w) {
    return w.clips.last();
}

// Returns the product of the opacities of the groups without layers around what is drawn.
inline float fragmentOpacityOf(const FragmentWalk& w) {
    return w.opacities.last();
}

// ---------------------------------------------------------------------------------------------------------------------
// Instances and records

// Returns the premultiplied color as the frame's records hold it. A frame for an 8-bit target holds it in [0, 1], and
// any frame holds alpha in [0, 1].
PrColor16 fragmentRecordColor(const FragmentWalk& w, PrColor c);

// Returns the box of the surface being drawn into: the current layer's box, or the target's.
PrIRect fragmentTargetBox(const FragmentWalk& w);

// Returns the texture as the frame's instances and records name it: its index in the frame's textures plus one, or zero
// for none. The entry reads the texture over the entry that `under` names, or over the color if `under` is zero. The
// entry is added on first use. A layer's entry holds the layer's position, moved by `shift`.
uint32_t fragmentTableEntry(FragmentWalk& w, uint32_t texture, uint32_t under, PrColor16 color,
    PrIVec2 shift = PrIVec2{0, 0});

// Returns the texture as the frame's instances and records name it, or zero for none. A stacked texture
// (FragmentStacked) names the entry that reads its layer over what it stacks on.
uint32_t fragmentTableOf(FragmentWalk& w, uint32_t texture);

// The paint of a command's instances: their premultiplied color, and their paint record.
struct FragmentInk {
    PrColor16 color;
    uint32_t paint;             // the paint record's index plus one, or zero for the color alone
    bool reads;                 // true if its compositing reads the destination
    bool writes;                // true if it replaces the destination with no blending (FragmentInstanceFlag_Writes)
};

// Returns the ink of the record and the premultiplied color. The record is added only if the color alone cannot paint
// it.
FragmentInk fragmentInkOf(FragmentWalk& w, const FragmentPaint& r, const float color[PR_NONNULL 4]);

// Computes the paint of a brush times a color, for a command whose fill geometry has `bounds` in the current space, and
// the premultiplied color that its instances carry. Returns false if it paints nothing.
bool fragmentMakePaint(FragmentWalk& w, const PrDrawBrush* PR_NULLABLE brush, PrColor color, PrRect bounds,
    FragmentPaint* out, float premultiplied[PR_NONNULL 4], const PrVec2* PR_NULLABLE unitPixels = nullptr);

// Returns the target pixels that a rectangle of the current space reaches.
PrIRect fragmentDeviceBox(const FragmentWalk& w, PrRect r);

// Returns the record of the clips in force, which is created the first time an instance needs it. Returns zero if the
// clips let through everything that is drawn.
uint32_t fragmentClipRecord(FragmentWalk& w);

// ---------------------------------------------------------------------------------------------------------------------
// Passes

// Each layer that the walk enters has one open pass, which takes every instance drawn into the layer until the walk
// leaves it, including those drawn after a nested layer. The frame runs its passes in the order that they close. A
// nested layer closes before the layer that it is drawn into, and a layer that is read has closed before anything reads
// it, so each pass follows the passes of the layers that it reads. Only a read of a layer's partial contents closes its
// pass while the layer is open (fragmentSplitList).
//
// Each instance records its pass, and the build sorts the instances by pass once the walk ends (fragmentOrderPasses),
// so that a pass remains one run of instances. The device draws a pass as it is, and the kept records of an embedded
// list (copyPrepared) remain a run that the walk appends in place.

// Adds the pass to the frame's passes, and returns its index there.
uint32_t fragmentAddPass(FragmentWalk& w, FragmentPass pass);

// Closes the pass, which then takes no more instances, and puts it next in the order that the frame runs.
void fragmentClosePass(FragmentWalk& w, uint32_t pass);

// Returns the open pass of the current layer.
FragmentPass& fragmentOpenPass(FragmentWalk& w);

// Adds the instance to the open pass of the current layer.
void fragmentAddInstance(FragmentWalk& w, const FragmentInstance& instance);

// Returns true if the layer is open and nothing has drawn into it: its first pass, which clears it, has done nothing
// else. Such a layer reads as transparent.
bool fragmentLayerIsBlank(const FragmentWalk& w, uint32_t layer);

// Splits the list where what follows reads what the list has drawn into `layer` so far, as a backdrop reads it. If the
// layer is open and its pass has done anything, the pass closes, so that it runs before the reader, and a new pass
// continues the layer. A layer that is not open is complete, and reading it splits nothing. A reader that can read a
// blank layer as transparency instead (fragmentLayerIsBlank) does not call this.
void fragmentSplitList(FragmentWalk& w, uint32_t layer);

// Returns an instance of the kind over a box of target pixels. Its local space is the box's pixels from its top left.
FragmentInstance fragmentBoxInstance(PrIRect b, FragmentCoverage kind);

// Covers the pixels of the box within the clip's box with the ink.
void fragmentDrawSolid(FragmentWalk& w, PrIRect box, const FragmentInk& ink);

// ---------------------------------------------------------------------------------------------------------------------
// Meshes

// Fills a polyline in target pixels.
void fragmentFillDevice(FragmentWalk& w, const PrPathPolyline& polyline, PrPathFillRule rule, bool antialias,
    const FragmentInk& ink);

// Fills a path in the current space.
void fragmentFillPath(FragmentWalk& w, const PrPath* path, PrPathFillRule rule, bool antialias, const FragmentInk& ink);

// ---------------------------------------------------------------------------------------------------------------------
// Commands

// Draws a shape. A filled shape that an instance evaluates is one instance. A path drawn without rotation or skew at a
// size that the atlas holds uses the atlas's coverage. Anything else is drawn as a path.
void fragmentDrawShape(FragmentWalk& w, const PrDrawCommand& c);

// ---------------------------------------------------------------------------------------------------------------------
// Glyphs

// Returns the texture of an atlas page. The texture is created at the end of the build.
uint32_t fragmentPageTexture(FragmentWalk& w, uint32_t page);

// Notes that the build reads the atlas page, whose texels then stay in place until the frame is prepared again
// (Fragment::pageReaders).
void fragmentReadPage(FragmentWalk& w, uint32_t page);

// ---------------------------------------------------------------------------------------------------------------------
// Layers

// A clip that lets through the whole box, and nothing outside it.
FragmentWalkClip fragmentClipOfBox(const FragmentWalk& w, PrIRect box);

// Starts drawing into a new layer over the box, which is not empty, and returns its texture. Drawing into the layer is
// clipped by the current clips if `clipped`, and otherwise only by the box.
uint32_t fragmentEnterLayer(FragmentWalk& w, PrIRect box, PrDrawLayerCause cause, bool clipped, bool precise = false);

// Closes the current layer's pass, and returns to drawing into the surface that the layer is drawn into, whose pass
// continues. Returns the bounds of what was drawn into the layer if the walk tracked them, and otherwise the layer's
// box.
PrIRect fragmentLeaveLayer(FragmentWalk& w);

// Returns a paint record that paints the color alone with the walk's operator and blend mode. Writes the color, which
// is white at `opacity`, to `color`.
FragmentPaint fragmentLayerPaint(const FragmentWalk& w, float opacity, float color[PR_NONNULL 4]);

// Draws the layer over the box through the record, whose compositing is set, times the color.
void fragmentCompositeLayer(FragmentWalk& w, uint32_t texture, PrIRect box, FragmentPaint& r,
    const float color[PR_NONNULL 4]);

// Returns the index in the frame's layers of the layer whose texture is `texture`, or kHashMissing if no layer of the
// frame has it, as a kept layer that the frame only reads does not.
uint32_t fragmentLayerIndex(const FragmentWalk& w, uint32_t texture);

// Returns the frame's layer whose texture is `texture`, which the frame must have.
FragmentLayer& fragmentLayerOf(const FragmentWalk& w, uint32_t texture);

// Makes the layer's texture exactly its extent with every mip level, and fills the levels after the first from what has
// been drawn into the layer.
void fragmentMipmapLayer(FragmentWalk& w, uint32_t texture);

// ---------------------------------------------------------------------------------------------------------------------
// The walk

// Pushes a clip. A rectangle that stays axis-aligned narrows the clip's rectangle, and a rounded or turned rectangle
// adds a shape that clip records evaluate. Any other clip draws its coverage, under the clips already in force, into a
// mask layer. The mask layer then replaces those clips for what draws under it.
void fragmentPushClip(FragmentWalk& w, const PrDrawCommand& c);

// Pops the innermost clip.
void fragmentPopClip(FragmentWalk& w);

// Draws the commands in order, under the walk's transform, clips and layers. A command that pushes a scope opens it for
// the commands after it, up to the one that pops it.
void fragmentRunCommands(FragmentWalk& w, const PrDrawCommand* commands, uint32_t count);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
