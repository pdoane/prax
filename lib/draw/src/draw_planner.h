// The planner's state: what the plans of a renderer share, the storage of a frame's plan, and what a frame keeps from
// plan to plan: the textures and values that a plan read, the Kept surfaces, and the retained contents of layers. The
// walk that makes a plan is the streamer's (draw_streamer.h).

#pragma once

#include "pr/atomic.h"
#include "pr/draw.h"
#include "pr/draw_items.h"
#include "pr/draw_plan.h"
#include "pr/draw_play.h"
#include "pr/draw_renderer.h"
#include "pr/geom.h"
#include "pr/hash_index.h"
#include "pr/path.h"
#include "pr/path_polyline.h"
#include "pr/raw_array.h"
#include "pr/vec.h"

#include "draw/src/draw_keyed.h"
#include "draw/src/draw_play.h"
#include "draw/src/draw_space.h"
#include "draw/src/draw_stream.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct DrawAtlas;
struct DrawColorAtlas;
struct DrawGlyphCache;
struct DrawRamp;
struct DrawRamps;

// The largest distance of a flattened curve from the curve, in surface pixels, for every Path that a plan holds.
constexpr float kDrawTolerance = 0.05f;

// The number of steps along a gradient's parameter at which a ramp's pieces that do not mix linearly hold colors.
constexpr uint32_t kDrawRampResolution = 256;

// The bit of an entry of a plan's order of passes of streams (DrawPlanStorage::streamOrder) that names a pass of steps
// rather than a pass of the stream.
constexpr uint32_t kDrawStreamSteps = 0x80000000u;

// ---------------------------------------------------------------------------------------------------------------------
// Frames' plans

// A texture that a plan read (pr/texture.h), and the count of its changes when it read it, which names what it held.
// Work made from it stays valid while the count holds. Where it is kept, it holds a reference to the texture.
struct DrawTextureUse {
    const PrTexture* texture;
    uint64_t changes;
};

// Releases the uses' references, and empties them.
void drawTexturesRelease(RawArray<DrawTextureUse>& uses);

// Where a layer's Kept surface lies, relative to its placement's translation by whole pixels: the pixels that its
// contents drew, those that they were drawn for, which a play that reads it needs within them, its format, and whether
// it holds the result of the layer's filter, rather than its contents.
struct DrawKeptPlace {
    PrIRect box;
    PrIRect covered;
    PrDrawSurfaceFormat format;
    bool filtered;
};

// A Kept surface that a frame keeps from plan to plan, under its key, and the textures that its texels show.
struct DrawKeptSurface {
    uint64_t key;
    uint64_t texels;            // over every mip level
    uint64_t used;              // the frame's prepare that last drew or read it
    DrawKeptPlace place;        // a layer's surface
    bool read;                  // a prepare after the one that drew it read it
    bool drawn;                 // the prepare in progress draws it, which a cancellation of its commands undoes
    RawArray<DrawTextureUse> textures;
};

// Frees a Kept surface's references.
void drawKeptRelease(DrawKeptSurface& surface);

// A frame's Kept surfaces: what one prepare draws, later prepares read, until the budget or idleness evicts it.
struct DrawKeptTable {
    DrawColorAtlas* PR_NULLABLE colors; // the pages of glyphs that paint themselves, made by the first plan to draw one
    RawArray<DrawKeptSurface> surfaces;
    KeyIndex index;             // `surfaces`, by key
    uint64_t texels;
    uint64_t prepare;            // the number of the prepare in progress
    RawArray<uint64_t> released; // keys that the next plan releases
};

// How the commands of a frame's prepare ended, as the function that the prepare registers on them learns it
// (prGpuCommandsOnDone), which may run on the device's thread after the frame is destroyed. The frame and the function
// each hold a reference, and the last release frees it.
struct DrawEnded {
    Atomic<uint32_t> references;
    Atomic<uint32_t> cancelled;
};

// What a plan read of a texture: its view and count of changes, read once for the plan, with a reference to the texture
// and to the view's GPU texture on `device` (prTextureHold), so the executor may record work that samples it. The
// plan's images sample whatever it holds, which a later prepare of the plan reads again (drawPlanRefresh), but pixels
// that the plan keeps show what it held, so the plan serves again only while a texture that they show (`kept`) holds
// it.
struct DrawPlanTexture {
    const PrTexture* texture;
    uint64_t changes;
    PrTextureView view;
    PrGpuDevice* PR_NULLABLE device;
    bool animates; // whether it animates (PrTextureFlag_Animates), read with the view
    bool kept;
};

// The storage of a frame's plan, which the next plan of the frame replaces.
struct DrawPlanStorage {
    PrDrawPlan plan;
    RawArray<PrDrawPlanSurface> surfaces;
    RawArray<PrDrawPlanView> views;
    RawArray<PrDrawPlanPass> passes;
    RawArray<uint32_t> reads;
    RawArray<uint32_t> slots;
    RawArray<PrDrawPlanStep> steps;
    RawArray<float> stepData;
    RawArray<PrDrawPlanPage> pages;
    RawArray<uint64_t> releases;
    PrDrawStream stream;                     // what a plan of streams draws (draw_streamer.h)
    RawArray<uint32_t> streamSurfaces;       // by pass of the stream, the surface that it draws into
    RawArray<uint32_t> streamOrder;          // the plan's passes in order: the stream's, and steps (kDrawStreamSteps)
    RawArray<PrDrawPlanPass> streamSteps;    // the passes of steps that streamOrder names
    RawArray<uint32_t> streamSnapshots;      // by pass of the stream, the view that its draws that read read, plus one
    uint64_t pageMask;                       // the atlas pages that the plan reads
    PrDrawStats stats;                       // the plan's counts

    // The textures that the plan read, each once (drawTextureRead), by texture.
    RawArray<DrawPlanTexture> textures;
    KeyIndex textureIndex;

    // Each read of a texture by the walk, in order, which what the walk keeps of a part of the plan (a Kept surface)
    // takes from where the part began, and how many of them read a texture that animates (PrTextureFlag_Animates), so
    // that a part of the plan whose count of them moved shows one (DrawUsesMark).
    RawArray<DrawTextureUse> uses;
    uint32_t animatingUses;

    // True if the plan drew retained contents whose surface a later play of them keeps or reads (drawRetain), which a
    // later prepare of the same play plans again to do.
    bool unsettled;
};

// Releases the references of the textures that the storage's plan read, and forgets them.
void drawPlanReleaseTextures(DrawPlanStorage& storage);

// Frees the storage's arrays and references.
void drawPlanStorageReset(DrawPlanStorage* storage);

// Returns true if `texture` holds what it held when a read of it saw `changes` (PrTextureView::changes), so that what
// was made from its texels then still stands.
bool drawTextureHolds(const PrTexture* texture, uint64_t changes);

// Returns what the texture holds for the storage's plan in progress, read the first time the plan reads it.
DrawPlanTexture& drawTextureOf(DrawPlanStorage& storage, const PrTexture* texture);

// Returns what the texture holds for the plan, as drawTextureOf does, and notes the use (DrawPlanStorage::uses).
const DrawPlanTexture& drawTextureRead(DrawPlanStorage& storage, const PrTexture* texture);

// Returns a hash of what a value gives, or zero for none.
uint64_t drawValueHash(const PrDrawValue* PR_NULLABLE value);

// Where a part of the plan began in its uses of textures (DrawPlanStorage::uses): the uses then, and how many of them
// read a texture that animates.
struct DrawUsesMark {
    uint32_t use;
    uint32_t animating;
};

// Returns where the plan is now in its uses of textures.
inline DrawUsesMark drawUsesMark(const DrawPlanStorage& storage) {
    return DrawUsesMark{.use = storage.uses.count, .animating = storage.animatingUses};
}

// Returns true if a use since `mark` read a texture that animates: pixels made from it are unlikely to serve for long.
inline bool drawUsesAnimate(const DrawPlanStorage& storage, DrawUsesMark mark) {
    return storage.animatingUses != mark.animating;
}

// Returns true if each use's texture holds for the plan in progress what it held at the use, and notes the uses. Marks
// the textures of pixels that serve as kept (DrawPlanTexture::kept).
bool drawTexturesCurrent(DrawPlanStorage& storage, const DrawTextureUse* uses, uint32_t count);

// Appends to `out` the plan's uses of textures from `first` to `end`, each texture once, with a reference of its own.
void drawTexturesKeep(const DrawPlanStorage& storage, uint32_t first, uint32_t end, RawArray<DrawTextureUse>* out);

// Returns the index of the frame's Kept surface of `key`, marked as read by the prepare in progress, or kArrayMissing
// if the frame keeps none, or if a texture that it shows has changed since it was drawn.
uint32_t drawKeptFind(DrawKeptTable& kept, DrawPlanStorage& storage, uint64_t key);

// Returns the hash of what a surface of a list source holds, `area` of `list` in `extent` texels of `format`, the key
// that it is kept under.
uint64_t drawSourceKey(const PrDrawList* list, PrRect area, PrUVec2 extent, PrDrawSurfaceFormat format, bool mipmapped);

// Returns the hash of what a surface of one period of spaced tiles holds, the tile of `image` and the gap after it, of
// `period` in brush space, in `extent` texels of `format`, the key that it is kept under.
uint64_t drawSpacedKey(const PrDrawImageFill& image, PrVec2 period, PrUVec2 extent, PrDrawSurfaceFormat format);

// Keeps a surface of `texels` that the prepare in progress draws, under `key`, which shows the textures of the plan's
// uses from `first` to `end`, and for a layer's surface, where it lies (`place`). A surface that the next prepare does
// not read is dropped then, so that contents that play once hold a texture no longer than a transient surface would.
void drawKeptAdd(DrawKeptTable& kept, const DrawPlanStorage& storage, uint64_t key, uint64_t texels, uint32_t first,
    uint32_t end, const DrawKeptPlace& place = {});

// Evicts the frame's Kept surfaces that no prepare read for a while, those that the prepare after the one that drew
// them did not read, and those least recently used past `budget` texels, into the plan's releases.
void drawKeptEvict(DrawKeptTable& kept, DrawPlanStorage& storage, uint64_t budget);

// Retained contents of a layer (drawRetain) that a plan drew: the plan that last drew or read them, and the textures
// that they showed when last drawn.
struct DrawRetained {
    uint64_t key;
    uint64_t used;
    RawArray<DrawTextureUse> textures;
    bool animates; // whether a texture that they showed animates, so that each plan draws them for itself
};

// A blur's kernel in the plan's step data, which every blur of its sigma reads.
struct DrawKernel {
    float sigma;
    uint32_t data;
    uint32_t count;
};

// A Kept surface that a plan draws, which the frame keeps once the plan is made: its key, or zero for one that the plan
// draws for itself alone after all, its texels, and the plan's uses of the textures that it shows, from `first` to
// `end`.
struct DrawKeptDrawn {
    uint64_t key;
    uint64_t texels;
    uint32_t first;
    uint32_t end;
    uint32_t animating;             // DrawPlanStorage::animatingUses at `first`
    DrawKeptPlace place;            // where a layer's surface lies
};

// A surface that a plan's walk has entered: the pass of the stream that draws into it now, and what a backdrop inside
// reads beneath what it holds: the surface of a layer that is not a backdrop root lies over the surface entered at
// `over` minus one, whose pixels `toOver` maps its pixels to, and `seen` is what lies beneath the layer, resampled the
// first time that a backdrop reads it, as a view plus one, or zero until then. Any other surface lies over nothing.
struct DrawStreamTarget {
    uint32_t surface;
    uint32_t pass;
    uint32_t over;
    PrMatrix3 toOver;
    uint32_t seen;
    bool root;      // the play's root surface, which lies over what lies beneath the target (DrawPlanDesc::beneath)
    bool read;      // what it held before it was complete was read, through a partial view or a snapshot of its box
    PrIRect drawn;  // the union of what its ended passes drew, if any drew

    // Where the executor reads no destination: the snapshot that the pass's draws that read it read, as a view plus
    // one, or zero for none yet, and the pass of steps that copies it, in the plan's streamSteps.
    uint32_t snapshot;
    uint32_t copy;
};

// State that the plans of one renderer share: scratch, and what its frames keep for its planner.
struct DrawPlanner {
    PrDrawCapabilities capabilities;
    PrDrawPlanReferenceFlags reference;
    DrawStreamFlags streamFlags;   // how the executor draws streams, from its capabilities
    DrawAtlas* atlas;
    DrawGlyphCache* glyphs;        // the lists of glyphs that paint themselves
    DrawRamps* ramps;              // the ramps of the gradients that plans paint
    uint64_t surfaceBudget;
    uint64_t nextPass;                        // the id of the last Draw pass planned (PrDrawPlanPass::id)
    RawArray<bool> renewed;                   // drawPlanRefresh's by texture of the plan, true if it read it again
    RawArray<bool> resolved;                  // drawPlanRefresh's by image of the stream, true if it resolved it again
    RawArray<DrawKernel> kernels;             // the blur kernels of the plan being made
    RawArray<float> kernel;                   // scratch: step data being made
    RawArray<DrawKeptDrawn> keptDrawn;        // scratch: the Kept surfaces that a plan draws
    RawArray<DrawStreamTarget> streamTargets; // scratch: the surfaces that a plan's walk is in, innermost last

    // The indexes of the play being planned and of the plays that fill its slots.
    DrawPlays plays;

    // The retained contents that plans drew, by key, and the number of the plan in progress.
    RawArray<DrawRetained> retained;
    KeyIndex retainedIndex;
    uint64_t plans;

    // What the scopes of the lists that plans read hold of keyed scopes (draw_keyed.h).
    DrawKeyedScopes keyed;

    // Scratch for lowering.
    PrPath* PR_NULLABLE path;
    PrPathPolyline polyline;
};

// Frees the planner's scratch.
void drawPlannerReset(DrawPlanner* planner);

// Writes the parts of `a` outside `b` to `out`, at most four disjoint boxes, and returns their number.
uint32_t drawBoxSubtract(PrIRect a, PrIRect b, PrIRect* out);

// How a layer's surface of retained contents is drawn.
enum {
    DrawRetain_Transient,          // drawn for this plan alone: contents that change
    DrawRetain_Draw,               // drawn into a Kept surface, which later plans read
    DrawRetain_Read,               // read from the frame's Kept surface, without drawing
};
typedef uint8_t DrawRetain;

// Returns how the surface of `key`, which names retained contents at a placement, is drawn, and writes where the kept
// surface lies to `place` if the frame keeps one. A play reads it only if the pixels that it needs, `need`, relative to
// the placement's translation by whole pixels, lie within those that it was drawn for. Contents keep their surface from
// their first play, so that a compositor's animation of their layer's opacity or transform composites it again and
// draws nothing else, and a frame that plays them again reads them. Contents that are `valued`, which change with the
// values of the play, keep it once they play a second time under the same values; and contents that show a texture
// whose texels changed since they were last drawn are drawn for the plan alone until the texture holds still; or for as
// long as it animates (PrTextureFlag_Animates), as a playing video does, which a later plan of the play draws so too. A
// surface that no later prepare reads is dropped at the next (drawKeptAdd). Sets `unsettled` if a later plan of the
// same play draws them otherwise.
DrawRetain drawRetain(DrawPlanner& planner, DrawPlanStorage& storage, DrawKeptTable& kept, uint64_t key, bool valued,
    PrIRect need, DrawKeptPlace* place, bool* unsettled);

// Notes the textures that the contents of `key`, which the plan drew, showed: the plan's uses from `from` on.
void drawRetainDrawn(DrawPlanner& planner, const DrawPlanStorage& storage, uint64_t key, DrawUsesMark from);

// Begins a plan: forgets the retained contents that no plan drew or read for a while.
void drawRetainedBegin(DrawPlanner& planner);

// A part of a list to render on its own: sibling items that close every scope that they open, played in `space`, which
// maps their space to the render's pixels and snaps as the walk that found them does, and `target`, which maps the
// space of the target that they are drawn for, which Target brushes are in, to those pixels. No scope around them
// plays. A translator renders the part of a list that its format cannot draw this way, without copying it.
struct DrawPart {
    const PrDrawList* list;      // the list that holds the items, which keeps them alive
    PrDrawItems items;
    DrawSpace space;
    PrAffine2 target{1, 0, 0, 1, 0, 0};
};

// What the plan of a play is for.
struct DrawPlanDesc {
    const PrDrawPlay* PR_NULLABLE play;
    const DrawPart* PR_NULLABLE part;           // when there is no play
    PrUVec2 extent;
    PrPixelFormat format;
    uint64_t keepPages;                       // the atlas pages that other frames' live plans read
    const PrDrawBeneath* PR_NULLABLE beneath; // what lies beneath the target
};

} // namespace pr_impl

PR_ASSUME_NONNULL_END
