// Streams: what a pass draws, in the records that the shaders read (draw_records.h), as the walk writes it.
//
// The walk gives each draw to its pass's stream as it lowers a leaf: its coverage's record, its color and the clips in
// force. The stream lowers it at once to instances, each with its program, its paint and its covers chosen and their
// records written, and groups the instances into runs, each of one mode, program and variant, that one pipeline draws,
// and on a device of slots, that one draw binds textures for: the pass's active set. An instance joins the newest open
// run of its class that no run opened after it overlaps, so that runs of one program join across the pipelines that the
// walk passes through, and the pass draws in few draws. Once the walk ends, the stream indexes each pass's runs,
// records, tiles, images and ramps (drawStreamFinish), which executors read (pr/draw_stream.h).

#pragma once

#include "pr/base.h"
#include "pr/draw.h"
#include "pr/draw_plan.h"
#include "pr/draw_records.h"
#include "pr/draw_stream.h"
#include "pr/geom.h"
#include "pr/hash.h"
#include "pr/hash_index.h"
#include "pr/path_polyline.h"
#include "pr/path_sparse.h"
#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns true and merges `b` into `a` if no texture of one differs from the other's: each zero where it reads none.
bool drawStreamMergeKeys(PrDrawStreamKeys& a, const PrDrawStreamKeys& b);

// The pixels that the union of two rectangles adds to theirs.
int64_t drawGrowth(PrIRect a, PrIRect b);

// The most rectangles that cover the pixels of a run (DrawStreamArea). A run's instances are often far apart, such as
// the edges of a shape whose interior another program draws, so that one rectangle around them all would hold back what
// lies between them.
constexpr uint32_t kDrawStreamAreaParts = 8;

// The pixels that a run's instances reach, within at most kDrawStreamAreaParts rectangles, by which runs that do not
// meet draw in another order than their instances.
struct DrawStreamArea {
    PrIRect bounds;
    PrIRect parts[kDrawStreamAreaParts];
    uint32_t partCount;

    bool meets(PrIRect box) const;

    // Adds a box. Once the parts are all in use, the box joins the part that it adds the fewest pixels to.
    void add(PrIRect box);
};

// ---------------------------------------------------------------------------------------------------------------------
// Shapes as the generic program computes them

// Returns true if corner `k` is curved: both of its radii are positive.
bool drawCurvedCorner(const PrDrawStreamCornerRect& c, uint32_t k);

// Returns true if every corner of a rectangle is a quarter of an ellipse or square (PrDrawPlanCornerRect), and no two
// corners' boxes of their radii meet, so that a point lies in at most one, as the generic program computes a rectangle.
bool drawEllipticCorners(const PrDrawStreamCornerRect& c);

// The kind of a shadow's corners (PrDrawStreamShadowKind): Box where its shape and its caster each have one ellipse's
// radii, within its half size, at every corner, or none.
uint32_t drawShadowKind(const PrDrawStreamShadow& shadow);

// A rectangle of corners of ellipses or square, as the generic program reads it (PrDrawStreamRounded): each corner's
// radii within the rectangle's size, as the CPU executor bounds them. A box shadow's are within its half size.
PrDrawStreamRounded drawRoundedOf(const PrDrawStreamCornerRect& c);

// A shadow of other corners than one radius at each, as the generic program reads it: each convex corner as an ellipse
// of its radii, and each concave one square.
PrDrawStreamRoundedShadow drawRoundedShadowOf(const PrDrawStreamShadow& shadow);

// A box shadow (PrDrawStreamShadowKind_Box), as the generic program reads it.
PrDrawStreamBoxShadow drawBoxShadowOf(const PrDrawStreamShadow& shadow);

// ---------------------------------------------------------------------------------------------------------------------
// Streams

// The items of a pass, of the stream's runs, groups, cells or slots, in the order added: the first and the last, or
// ~0u, and each item's next (DrawStreamRunState::next and the others), so that the pass is read without the others.
struct DrawStreamChain {
    uint32_t first = ~0u;
    uint32_t last = ~0u;
};

// A run of a stream: what its instances draw with, the pixels that they reach, and how many it has. `pending` holds the
// boxes of the instances that joined it last while their union adds few pixels to theirs, as the glyphs of a line do,
// which join the area at once, so that the area's cost follows its runs of neighbours rather than its instances.
struct DrawStreamRunState {
    PrDrawStreamMode mode;
    PrDrawStreamProgram program;
    uint32_t variant;
    PrDrawStreamKeys keys;
    DrawStreamArea area;
    PrIRect pending;
    PrIRect reach;                  // the union of its instances' boxes
    uint64_t pixels;
    uint32_t pass;                  // the pass that it draws in
    uint32_t index;                 // among the runs of its pass
    uint32_t count;                 // of its instances
    uint32_t next;                  // the next run of its pass (DrawStreamChain)

    bool meets(PrIRect box) const;
    void add(PrIRect box);
};

// The most open runs that an instance looks back over for a run of its class.
constexpr uint32_t kDrawStreamWindow = 32;

// How a stream lowers and orders its instances, as its executor draws them.
enum : uint32_t {
    DrawStreamFlag_Order = 1 << 0,  // instances move to earlier runs that nothing between them overlaps
    DrawStreamFlag_Slots = 1 << 1,  // the device binds textures through slots, so a run's instances read one set
    DrawStreamFlag_Slabs = 1 << 2,  // large shapes divide into slabs (drawSlabsOf)

    // A run's instances that read the destination lie apart, which the device reads without the writes of the instances
    // before them in their draw.
    DrawStreamFlag_ReadsApart = 1 << 3,

    // A large opaque instance leaves out the instances before it that it hides whole (drawStreamDraw).
    DrawStreamFlag_Occlude = 1 << 4,
};
typedef uint32_t DrawStreamFlags;

// Returns how a stream lowers and orders its instances for an executor of `flags`: as its stream flags
// (PrDrawExecutorFlag_StreamSlots and the others) say, with large opaque instances leaving out what they hide.
DrawStreamFlags drawStreamFlagsOf(PrDrawExecutorFlags flags);

// The most clips of other shapes than rectangles that a draw of a stream reads, each a cover of its instances beside
// the draw's own.
constexpr uint32_t kDrawStreamClipCovers = kPrDrawStreamCovers - 1;

// The clips in force for a draw, as a stream reads them: the rectangle of the clips that are axis-aligned rectangles,
// in the pass's pixels; the whole pixels that the clips leave; and the covers of the clips of other shapes, each of a
// record in the stream's shapes (PrDrawStreamCover_Rounded or Wedge, and kPrDrawStreamCoverInvert) or of a view of the
// pass's slots whose alpha is the coverage of the clips that it draws (PrDrawStreamCover_View), with the texture that
// each reads (PrDrawStreamKeys::covers).
struct DrawStreamClip {
    PrRect rect;
    PrIRect box;
    PrDrawStreamCoverRef covers[kDrawStreamClipCovers];
    uint32_t keys[kDrawStreamClipCovers];
    uint32_t coverCount;
};

// What a draw paints its pixels with: its color, premultiplied, times its paint (PrDrawStreamPaintForm), whose record
// lies at the byte offset `at` of the stream's records, of the gradient `gradient` (PrDrawStreamRampRecord::form) for a
// Ramp, and for an Image or a View, of the texture of `texture` (PrDrawStreamKeys::paint: the stream's image plus one,
// or a slot's view), read through the sampler `sampler` less one; and how it composites: blended, added, or by reading
// the destination as `facts` say (PrDrawStreamInstanceQuad::facts), with a color or a View paint alone. An Image paint
// whose taps stay within its image's rect names the stream's edges of it plus one (`edges`, drawStreamImageWithin).
struct DrawStreamInk {
    PrColor16 color;
    PrDrawStreamPaintForm paint;
    uint32_t at;
    uint32_t gradient;
    uint32_t texture;
    uint32_t sampler;
    PrDrawStreamMode mode;
    uint32_t facts;
    uint32_t edges;
};

// The edges of an Image paint whose image keeps its taps within its rect (PrDrawStreamImageFlag_Within), which cut the
// pass's pixels into three columns and three rows: the first column holds the pixels whose point a filter would read
// past the rect's low edge, and the last those past its high edge, which `x` begins; so do the rows, which `y` begins.
// A pixel lies in a part by its center. The middle part samples as `record` does, and the others hold the point along
// the axes that they lie past at the edge texels' centers, `u` and `v` in the rect's points; their records are written
// as draws first reach them (`at`, by row and column, ~0u until then). Draws that are not cut at the edges paint the
// image without the flag (`loose`, whose `at` is ~0u until a draw does).
struct DrawStreamEdges {
    int32_t x[2];
    int32_t y[2];
    float u[2];
    float v[2];
    PrDrawStreamSampleRecord record;
    uint32_t image;
    uint32_t at[9];
    DrawStreamInk loose;
};

// Returns the ink of a color alone.
inline DrawStreamInk drawStreamInkOf(PrColor16 color) {
    return DrawStreamInk{.color = color, .paint = PrDrawStreamPaintForm_Color};
}

// A draw as the walk gives it to a stream: the box of the pass's pixels that it may change, its coverage and the
// coverage's record (as in a plan's values: PrDrawPlanQuad and what follows it, or none for Solid), and its ink.
struct DrawStreamDraw {
    PrIRect box;
    PrDrawCoverage coverage;
    const void* PR_NULLABLE record;
    DrawStreamInk ink;
    bool aliased;
};

// An instance before it joins a run: its quad, how it draws, how many covers it has, the textures that it reads, and a
// Ramp paint's gradient (PrDrawStreamRampRecord::form), which its variant names.
struct DrawStreamInstance {
    PrDrawStreamInstanceQuad q;
    PrDrawStreamMode mode;
    uint32_t coverCount;
    PrDrawStreamKeys keys;
    uint32_t gradient;
};

// What decides the runs that an instance may join: how it draws, its program and the program's variant, and the
// textures that it reads.
struct DrawStreamClass {
    PrDrawStreamMode mode;
    PrDrawStreamProgram program;
    uint32_t variant;
    PrDrawStreamKeys keys;
};

// Instances of one class that join a run together, over the union of their boxes: a draw's instance, or the entries of
// an atlas drawn at once. They lie in the stream's quads from `first`; Solid instances in a Glyph run read a white
// texel.
struct DrawStreamGroup {
    DrawStreamClass klass;
    PrIRect box;
    uint64_t pixels;                // the pixels of its instances' boxes
    uint32_t run;
    uint32_t first;
    uint32_t count;
    uint32_t next;                  // the next group of its pass (DrawStreamChain)
    bool white;
};

// What decides what a list adds to a stream: the list, by id; its space; the clips in force where none is a shape; the
// opacity; and the walk's flags.
PR_NO_PADDING_BEGIN
struct DrawStreamFragmentKey {
    uint64_t list;
    PrDAffine2 space;
    PrDAffine2 snap;
    PrRect clipRect;
    PrIRect clipBox;
    float opacity;
    uint32_t flags;
};
PR_NO_PADDING_END

// What a walk of a list added to a frame's stream: its groups, their instances and the records that they name, as
// ranges of the stream's; the walk's draws; and the atlas pages that its instances read, whose entries were found as of
// the atlas's stamp `stamp` (drawAtlasKeep).
struct DrawStreamFragment {
    DrawStreamFragmentKey key;
    uint64_t pages;
    uint64_t stamp;
    uint32_t hash;
    uint32_t firstGroup;
    uint32_t groupCount;
    uint32_t firstQuad;
    uint32_t quadCount;
    uint32_t firstShape;
    uint32_t shapeBytes;
    uint32_t firstRampUse;
    uint32_t rampUseCount;
    uint32_t firstImageUse;
    uint32_t imageUseCount;
    uint32_t draws;
};

// Where a stream stood as a fragment began: its passes, slots, cells, groups, quads and records, and the atlas pages of
// the fragments around it.
struct DrawStreamMark {
    uint32_t passes;
    uint32_t slots;
    uint32_t cells;
    uint32_t group;
    uint32_t quad;
    uint32_t shape;
    uint32_t rampUse;
    uint32_t imageUse;
    uint64_t pages;
};

// The most runs that a stream remembers as those that instances moved to last (DrawStream::recent).
constexpr uint32_t kDrawStreamRecent = 8;

// The most boxes that a watched pass keeps of what it drew (drawStreamWatch), which bounds the cost of looking over
// them.
constexpr uint32_t kDrawStreamWatchMax = 32;

// A pass of a stream: the runs of the instances that draw into one surface, and where the next instance of a class may
// go. Its open runs are the newest of its runs, at most kDrawStreamWindow, in the order opened.
struct DrawStreamPass {
    uint32_t window[kDrawStreamWindow];
    uint32_t open;

    // The open runs that instances moved to last, each of its own class: one of its class joins it at once where it
    // meets nothing that the runs opened after it reach.
    uint32_t recent[kDrawStreamRecent];
    uint32_t recentCount;
    uint32_t tail;                  // the run that the last instance joined, or ~0u
    uint32_t last;                  // the run opened last, or ~0u
    uint32_t runCount;
    uint32_t count;                 // of its instances
    uint32_t slots;                 // the pass that holds the slots that it reads: itself, or one it goes on from
    uint32_t slotCount;             // of the slots that it holds (drawStreamSlot)
    uint32_t cellCount;             // of its paths' cells (DrawStream::cells)
    PrIRect bounds;                 // the union of its instances' boxes
    DrawStreamGroup gathered;       // the group that instances gather in before it joins a run, if it has any

    // Where it is watched (drawStreamWatch): the first of the stream's watched boxes that are its, or ~0u where it is
    // not; and whether it drew more than kDrawStreamWatchMax of them.
    uint32_t watch;
    bool overflowed;

    // The span of the stream's tiles that its cells' records lie in, empty where it has none.
    uint32_t tileLo;
    uint32_t tileHi;

    // Its runs, groups and cells; of a pass that holds slots, its slots; and its paints' records that name an image or
    // a ramp (DrawStream::patches), the last of which is at `lastPatch`.
    DrawStreamChain runs;
    DrawStreamChain groups;
    DrawStreamChain cells;
    DrawStreamChain slotItems;
    DrawStreamChain patches;
    uint32_t lastPatch = ~0u;

    // The span of the stream's records that its instances read, empty where `recordLo` exceeds `recordHi`.
    uint32_t recordLo = ~0u;
    uint32_t recordHi = 0;
};

// A gradient's ramp that a stream paints: its table, which the stream holds a reference to (drawRampRetain), and its
// pieces and colors in the stream's. Its pieces' colors (PrDrawRampPiece::first) index its own.
struct DrawStreamRamp {
    const PrDrawRampTable* table;
    uint32_t firstPiece;
    uint32_t pieceCount;
    uint32_t firstColor;
    uint32_t colorCount;
};

// A Ramp paint's record in a stream's records: its byte offset, and the stream's ramp that it paints, which the record
// names by index (PrDrawStreamRampRecord::ramp) until an executor names it as its own.
struct DrawStreamRampUse {
    uint32_t at;
    uint32_t ramp;
};

// The ramps that a stream paints: each once, its pieces and their colors, premultiplied, and the records that paint
// them.
struct DrawStreamRamps {
    RawArray<DrawStreamRamp> ramps;
    KeyIndex index;                 // `ramps`, by their tables' addresses
    RawArray<PrDrawRampPiece> pieces;
    RawArray<PrColor> colors;
    RawArray<DrawStreamRampUse> uses;

    // Empties them, releasing their tables, and keeps their storage; reset() frees it.
    void clear();
    void reset();
};

// An Image paint's record in a stream's records: its byte offset and the stream's image that it samples, by which a
// fragment's replay names its images again.
struct DrawStreamImageUse {
    uint32_t at;
    uint32_t image;
};

// The images that a stream's paints sample, each once, and the records that sample them.
struct DrawStreamImages {
    RawArray<PrDrawStreamImage> images;
    HashIndex index;                // `images`, by the hash of what they are
    RawArray<DrawStreamImageUse> uses;

    // Empties them, releasing their textures, and keeps their storage; reset() frees it.
    void clear();
    void reset();
};

// A view that the instances of a pass read, by the pass's slot of the order in which it was added, and whether an Image
// paint samples it, through a sampler, rather than reading its texel at each pixel.
struct DrawStreamSlotEntry {
    uint32_t pass;  // that holds it (DrawStreamPass::slots)
    uint32_t added; // the pass that it was added in, which reads it from then on
    uint32_t view;
    uint32_t next;  // the next slot of its pass (DrawStreamChain)
    bool sampled;
};

// A paint's record that a pass's written records name its image or ramp in (prDrawStreamWriteRecords): its offset, the
// stream's image or ramp, which, and the next of its pass (DrawStreamChain).
struct DrawStreamPatch {
    uint32_t at;
    uint32_t item;
    uint32_t next;
    bool ramp;
};

// What a stream reads of one pass (prDrawStreamPass), as of the pass it read last, or ~0u: its runs, in order; its
// cells, whose records count from the pass's tiles; the images and ramps that its paints read, by index, each once and
// in increasing order, and of each ramp its first piece among the pass's; the views of its slots; the bytes of its
// instances as written; and its ramps' pieces and colors. `marks` holds, by image and then by ramp, the read that last
// found it.
struct DrawStreamPassIndex {
    uint32_t pass = ~0u;
    RawArray<PrDrawStreamRun> runs;
    RawArray<PrDrawStreamTileCell> cells;
    RawArray<uint32_t> images;
    RawArray<uint32_t> ramps;
    RawArray<uint32_t> rampPieces;
    RawArray<PrDrawStreamSlot> slots;
    RawArray<uint32_t> marks;
    uint32_t reads;
    uint32_t instanceBytes;
    uint32_t rampPieceCount;
    uint32_t rampColorCount;
};

// A frame's streams: its passes, each a surface's; its runs, in the order opened, each a pass's; its instances, in
// groups in the order added, each of which joined a run; and the records of its shapes and paints, which instances name
// by byte offset. The fragments of the lists that its walk added are kept for the next frame's walk, which adds those
// of the lists it walks alike again (drawStreamReplay).
struct DrawStream {
    DrawStreamFlags flags;

    RawArray<DrawStreamPass> passes;
    uint32_t pass;                  // the pass that instances go into
    RawArray<DrawStreamSlotEntry> slots;
    RawArray<DrawStreamRunState> runs;
    RawArray<DrawStreamGroup> groups;
    RawArray<PrDrawStreamInstanceQuad> quads;
    RawArray<DrawStreamFragment> fragments;
    RawArray<uint8_t> shapes;

    // Its paths' tiles of segments, and the coverage of those of more segments than the Tiles program integrates
    // (PrDrawStreamCellFactor_Dense); and their cells, each with the next of its pass (DrawStreamChain), numbered
    // within its pass. A cell cover names its pass's coverage texture plus one, its cell's texel by `texel`, and no
    // extent, which prDrawStreamWriteInstances gives it.
    RawArray<float> tiles;
    RawArray<PrDrawStreamTileCell> cells;
    RawArray<uint32_t> cellNext;

    // The paints' records that name images and ramps, of each pass in a chain (DrawStreamPass::patches).
    RawArray<DrawStreamPatch> patches;
    PrPathSparseRasterizer* PR_NULLABLE sparse;

    DrawStreamRamps ramps;
    DrawStreamImages images;
    RawArray<DrawStreamEdges> edges;    // the edges of the frame's Image paints within their rects
    RawArray<uint32_t> imageScratch;    // what each image of a fragment replayed became, in pairs
    RawArray<PrIRect> watched;          // the boxes that the watched passes drew, innermost pass's last

    mutable DrawStreamPassIndex index;  // what it read of a pass last, which reading another replaces

    uint64_t pages;                 // the atlas pages that its instances read
    uint32_t sealed;                // the quads that the fragments added hold, which an opaque instance leaves be
    uint32_t occluded;              // the groups that opaque instances left out whole
    uint64_t fragmentPages;         // the atlas pages that the instances of the innermost fragment begun read

    // The last frame's groups, instances, records, ramps and fragments, and an index of the fragments by key.
    struct {
        RawArray<DrawStreamGroup> groups;
        RawArray<PrDrawStreamInstanceQuad> quads;
        RawArray<uint8_t> shapes;
        DrawStreamRamps ramps;
        DrawStreamImages images;
        RawArray<DrawStreamFragment> fragments;
        HashIndex index;
    } prior;

    // Begins a frame: empties the stream, keeps its storage, and keeps what it holds as the last frame's. reset() frees
    // both.
    void clear();
    void reset();
};

// Appends a record to the stream's shapes and returns its byte offset, a multiple of 16.
uint32_t drawStreamRecord(DrawStream& s, const void* record, uint32_t size);

// Writes a Ramp paint's record, of the ramp of `table` whose pieces index `colors`, premultiplied, to the stream's
// records, naming its ramp and its first piece where the stream holds them, and returns its ink in `color`.
DrawStreamInk drawStreamRamp(DrawStream& s, PrDrawStreamRampRecord record, const PrDrawRampTable* table,
    const PrDrawRampPiece* pieces, uint32_t pieceCount, const PrColor* colors, uint32_t colorCount, PrColor16 color);

// Writes an Image paint's record, of `image`, to the stream's records, naming the stream's image, and returns its ink
// in `color`.
DrawStreamInk drawStreamImage(DrawStream& s, PrDrawStreamSampleRecord record, const PrDrawStreamImage& image, PrColor16 color);

// Writes the record of an Image paint that pads `image` and keeps its taps within the rect, as drawStreamImage does,
// with the image flagged so (PrDrawStreamImageFlag_Within), and returns its ink, whose draws the stream cuts at its
// edges (DrawStreamEdges). Its record maps the pixels upright, and its sampler reads one level, through a filter of one
// or four taps. A draw that is not cut at the edges paints the ink as drawStreamLoose gives it.
DrawStreamInk drawStreamImageWithin(DrawStream& s, PrDrawStreamSampleRecord record, const PrDrawStreamImage& image,
    PrColor16 color);

// Returns the ink as a draw that the stream does not cut at its edges paints it: an Image paint within its rect, of its
// image without PrDrawStreamImageFlag_Within, and any other ink as it is.
DrawStreamInk drawStreamLoose(DrawStream& s, const DrawStreamInk& ink);

// Writes the record of the Ramp paint of a gradient, whose brush space `fromSurface` maps the pass's pixels to, but for
// its ramp's place, which drawStreamRamp names, to `out`. Returns false if it paints nothing anywhere: a linear
// gradient whose ends are one point, a radial one whose circles are one, or a diamond without area.
bool drawStreamGradient(const PrDrawBrush& brush, PrAffine2 fromSurface, PrDrawStreamRampRecord* out);

// Returns the sampler that an Image paint reads its image through (kPrDrawStreamSamplers): along each axis, the address
// mode of its extend, as an executor holds the image's texels alone in a texture of their own; and nearest for Nearest,
// trilinear and anisotropic for Mipmap, which reads the levels of an image that has them, and bilinear for Linear.
uint32_t drawStreamSampler(PrDrawExtend x, PrDrawExtend y, PrDrawSampling kind);

// Returns `fromSurface`, which maps the pass's pixels to brush space, then the map of an image paint's tile of brush
// space to the rectangle from (0, 0) to `to`.
PrAffine2 drawStreamTileMap(PrAffine2 fromSurface, PrRect tile, PrVec2 to);

// Returns the record of an Image paint that maps the pass's pixels by `m` to the points of its texture, which holds one
// copy, read through `texture`, and repeated along each axis as `x` and `y` say: by its sampler (drawStreamSampler),
// but for copies filtered each on their own (`clamped`), which the record reads of the copy alone
// (PrDrawStreamSampleRecord::copies).
PrDrawStreamSampleRecord drawStreamSample(PrAffine2 m, uint32_t texture, PrDrawExtend x, PrDrawExtend y, bool clamped,
    PrDrawSampling kind);

// Writes the record of a clip's shape, a rounded rectangle, to the stream's shapes, and returns its cover.
PrDrawStreamCoverRef drawStreamClipShape(DrawStream& s, const PrDrawPlanCornerRect& shape, PrAffine2 fromSurface);

// Writes the record of a clip's wedge to the stream's shapes, and returns its cover.
PrDrawStreamCoverRef drawStreamClipWedge(DrawStream& s, const PrDrawPlanWedge& wedge, PrAffine2 fromSurface);

// Lowers a draw to the stream's instances under the clips in force. Returns false, and adds nothing, if its coverage is
// not one that a stream draws alone: a path, or a shape or shadow of other corners than ellipses', which the walk then
// draws otherwise.
bool drawStreamDraw(DrawStream& s, const DrawStreamDraw& d, const DrawStreamClip& clip);

// Draws atlas entries, each an instance that reads its page, in `given` under the clips in force, as a draw that is not
// cut at an image's edges paints it (drawStreamLoose).
void drawStreamAtlas(DrawStream& s, const PrDrawPlanAtlasEntry* entries, uint32_t count, const DrawStreamInk& given,
    const DrawStreamClip& clip);

// Fills the polyline, in the pass's pixels, by `rule` in `given`, as a draw that is not cut at an image's edges paints
// it (drawStreamLoose), under the clips in force: the spans of pixels that it covers whole as instances of their own,
// and each tile that its edges cross as an instance that reads its cell, whose coverage the executor computes from the
// tile's segments. With `aliased` a pixel is covered if its cell covers at least half of it.
void drawStreamPath(DrawStream& s, const PrPathPolyline& polyline, PrPathFillRule rule, const DrawStreamInk& given,
    bool aliased, const DrawStreamClip& clip);

// Begins a pass, into which instances go until drawStreamPassEnd, and returns the pass that they went into.
uint32_t drawStreamPassBegin(DrawStream& s);
void drawStreamPassEnd(DrawStream& s, uint32_t outer);

// Ends `pass`, which nothing more goes into, and returns a new pass that goes on where it ended, into which the
// instances that would have gone into it go, `pass` included where it is the pass that instances go into. The new pass
// is watched where `pass` was, with what `pass` drew since, and shares the slots of `pass`, those added to either later
// included, so that what reads a slot given before the split draws in either.
uint32_t drawStreamPassSplit(DrawStream& s, uint32_t pass);

// Watches what the pass draws from now on, forgetting what it drew before: the boxes of its instances, which
// drawStreamWatched returns, until the pass ends.
void drawStreamWatch(DrawStream& s, uint32_t pass);

// Returns the boxes of the instances that the pass drew since drawStreamWatch, `count` of them, or null if it drew more
// than kDrawStreamWatchMax of them or is not watched.
const PrIRect* PR_NULLABLE drawStreamWatched(const DrawStream& s, uint32_t pass, uint32_t* count);

// Adds `view` to the views that the instances of the pass, and of the passes that read its slots, read, and returns its
// slot plus one.
uint32_t drawStreamSlot(DrawStream& s, uint32_t view, bool sampled);

// Clears `box` of the pass's pixels to transparent, in its place among the pass's instances.
void drawStreamClear(DrawStream& s, PrIRect box);

// Draws the view of slot `slot` (drawStreamSlot), of one channel if `single`, over `box`, read at each pixel, times
// `color`, under the clips in force, and times the alpha of the view of slot `mask` at each pixel unless it is zero: a
// layer's surface composited, in `mode`, Blend, Add or Read, by `facts` for Read (PrDrawStreamInstanceQuad::facts), for
// which the mask multiplies the view (kPrDrawStreamCoverPaint). Read with an operator that changes what the view does
// not cover reads it as transparent past its box.
void drawStreamView(DrawStream& s, uint32_t slot, bool single, PrIRect box, PrColor16 color, const DrawStreamClip& clip,
    uint32_t mask, PrDrawStreamMode mode, uint32_t facts);

// Ends the stream once the walk is done: indexes what each pass holds as executors read it (prDrawStreamPass).
void drawStreamFinish(DrawStream& s);

// Returns the hash of a fragment's key.
inline uint32_t drawStreamFragmentHash(const DrawStreamFragmentKey& key) {
    return uint32_t(prHashBytes(&key, sizeof(key), 0));
}

// Returns the last frame's fragment of `key`, or null.
const DrawStreamFragment* PR_NULLABLE drawStreamFragmentFind(const DrawStream& s, const DrawStreamFragmentKey& key);

// Begins a fragment: returns where the stream stands.
DrawStreamMark drawStreamMark(DrawStream& s);

// Ends the fragment begun at `mark`, the walk of the list of `key` that drew `draws` draws, whose atlas entries were
// found as of `stamp`, and keeps it for the next frame, unless it drew what a fragment does not hold. Returns true if
// it keeps it.
bool drawStreamFragmentAdd(DrawStream& s, const DrawStreamFragmentKey& key, const DrawStreamMark& mark, uint32_t draws,
    uint64_t stamp);

// Returns the last frame's image that the Image paint `i` of a fragment of the last frame samples.
inline const PrDrawStreamImage& drawStreamFragmentImage(const DrawStream& s, const DrawStreamFragment& f, uint32_t i) {
    return s.prior.images.images.data[s.prior.images.uses.data[f.firstImageUse + i].image];
}

// Adds a fragment of the last frame again, as a walk of its list would, once its atlas pages are kept for this frame;
// and keeps it for the next frame.
void drawStreamReplay(DrawStream& s, const DrawStreamFragment& f);

} // namespace pr_impl

// The stream as executors name it (pr/draw_stream.h).
struct PrDrawStream : pr_impl::DrawStream {};

PR_ASSUME_NONNULL_END
