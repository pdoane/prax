// Draw streams as executors read them. A frame's streams (PrDrawPlan::stream) hold what each Draw pass of its plan
// draws (PrDrawPlanPass::stream): runs of instances, each that one program draws in one mode, in order, and the records
// that they read (pr/draw_records.h). An executor reads a pass (prDrawStreamPass) and writes its instances, records and
// ramps into memory of its own (prDrawStreamWriteInstances and the others), where they name its textures and ramps in
// place of the stream's. What reading a pass costs follows what the pass holds, whatever the size of the stream.
//
// A plan's streams live as long as the plan.

#pragma once

#include "pr/base.h"
#include "pr/color.h"
#include "pr/draw_lower.h"
#include "pr/draw_plan.h"
#include "pr/draw_records.h"
#include "pr/geom.h"
#include "pr/texture.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// How a run's instances draw.
enum {
    PrDrawStreamMode_Blend,         // blended over the destination
    PrDrawStreamMode_Opaque,        // replacing what they cover, unblended
    PrDrawStreamMode_Add,           // added to the destination, one and one
    PrDrawStreamMode_Read,          // composited by reading the destination: the target or the pass's snapshot
    PrDrawStreamMode_Write,         // replacing the destination, unblended and unclipped
};
typedef uint8_t PrDrawStreamMode;

// The textures that a run's instances read, as a device of slots binds them for its draw, each zero where they read
// none: their paint's image, of the pass's images (PrDrawStreamPassData::images) plus one, or its view, the pass's slot
// plus one with kPrDrawStreamKeySlot set, and kPrDrawStreamKeySingle where the view's surface holds one channel; their
// paint's sampler plus one; and each cover's view, the pass's slot plus one, its cell's coverage texture with
// kPrDrawStreamKeyImage set, or its atlas page plus one with kPrDrawStreamKeyPage set.
PR_NO_PADDING_BEGIN
typedef struct PrDrawStreamKeys {
    uint32_t paint;
    uint32_t sampler;
    uint32_t covers[kPrDrawStreamCovers];
} PrDrawStreamKeys;
PR_NO_PADDING_END
PR_CONSTANT uint32_t kPrDrawStreamKeySlot = 0x80000000u;
PR_CONSTANT uint32_t kPrDrawStreamKeySingle = 0x40000000u;
PR_CONSTANT uint32_t kPrDrawStreamKeyImage = 0x40000000u;
PR_CONSTANT uint32_t kPrDrawStreamKeyPage = 0x20000000u;

// A run of a pass: instances that one program draws, specialized by `variant` (kPrDrawStreamImageSingle and the
// others), in one mode, in order, which one draw draws; the textures that they read; the union of their boxes; the
// pixels of their boxes; and how many it has.
typedef struct PrDrawStreamRun {
    PrDrawStreamKeys keys;
    PrIRect box;
    uint64_t pixels;
    uint32_t count;
    uint32_t variant;
    PrDrawStreamProgram program;
    PrDrawStreamMode mode;
} PrDrawStreamRun;

// A view that a pass's instances read, by slot: the plan's view, and whether an Image paint samples it through a
// sampler rather than reading its texel at each pixel.
typedef struct PrDrawStreamSlot {
    uint32_t view;
    bool sampled;
} PrDrawStreamSlot;

// What the paints of a stream's image read of its texture past its rect (PrDrawStreamImage::flags). An executor samples
// the rect where its texture holds it, unless the paints' taps would read texels around it that they may not.
enum {
    // The paints' taps lie within the rect, where the version of the picture that the texture holds has at least the
    // source's texels along each axis: the stream holds a point that a filter would read past the rect's edge texels at
    // their centers, drawn apart from the rest (drawStreamImageWithin).
    PrDrawStreamImageFlag_Within = 1u << 0,

    // The paints may read the texels around the rect (PrDrawSamplingFlag_Oversample).
    PrDrawStreamImageFlag_Oversample = 1u << 1,

    // The paints' samplers extend the rect past its edges, by Repeat or Reflect, or as copies that are each filtered on
    // their own (kPrDrawStreamCopies), which they read as the whole of a texture.
    PrDrawStreamImageFlag_Whole = 1u << 2,
};
typedef uint8_t PrDrawStreamImageFlags;

// An image that a stream's Image paints sample: `rect` of a texture's picture, in the texels of its source as
// `orientation` displays it (prDrawSourceTexture), which the stream holds a reference to; the brightest color that it
// paints, or zero for no limit (PrDrawImageFill::limit); how its paints sample it, by kind alone; and what they read
// past the rect (`flags`). Its paints' records (PrDrawStreamSampleRecord) map pixels to points of the rect from (0, 0)
// to (1, 1), whatever the texture holds.
//
// What the texture holds is read for each prepare of a plan, which kept fragments of the stream do not depend on: its
// view, `image`, as of its count of changes, `changes`, and the rect's texels of the version that it holds, `texels`
// (prTextureViewRect). A texture that holds nothing has a view of no texture, and its paints draw nothing.
typedef struct PrDrawStreamImage {
    const PrTexture* texture;
    PrRect rect;
    PrTextureOrientationFlags orientation;
    float limit;
    PrDrawSampling sampling;
    PrDrawStreamImageFlags flags;
    uint64_t changes;
    PrDrawPlanImage image;
    PrRect texels;
} PrDrawStreamImage;

// What a pass of a stream holds, as an executor reads it: its runs, in order, and their instances; the bytes of its
// instances and of its records as they are written (prDrawStreamWriteInstances, prDrawStreamWriteRecords), and the
// offset that its instances' records count from, so that an instance's record at offset o is the written records' at o
// - recordBase; the tiles of its paths' segments, and its cells, whose records count from `tiles` in floats; the
// stream's images and ramps that its paints read, each once, which its written records name by their place here; the
// pieces and colors of those ramps (prDrawStreamWriteRamps); the union of its instances' boxes; and the views that its
// slots read, by slot.
typedef struct PrDrawStreamPassData {
    const PrDrawStreamRun* PR_NULLABLE runs;
    uint32_t runCount;
    uint32_t instanceCount;
    uint32_t instanceBytes;
    uint32_t recordBytes;
    uint32_t recordBase;
    const float* PR_NULLABLE tiles;
    uint32_t tileCount;
    uint32_t cellCount;
    const PrDrawStreamTileCell* PR_NULLABLE cells;
    const uint32_t* PR_NULLABLE images;
    uint32_t imageCount;
    uint32_t rampCount;
    const uint32_t* PR_NULLABLE ramps;
    uint32_t rampPieceCount;
    uint32_t rampColorCount;
    PrIRect bounds;
    const PrDrawStreamSlot* PR_NULLABLE slots;
    uint32_t slotCount;
} PrDrawStreamPassData;

// Reads pass `pass` of the stream, in time proportional to what the pass holds. What `out` points to is the stream's
// until it reads another pass, here or by a writer below, so an executor reads its passes one at a time.
void prDrawStreamPass(const PrDrawStream* stream, uint32_t pass, PrDrawStreamPassData* out);

// Returns the stream's image `image`.
const PrDrawStreamImage* prDrawStreamImage(const PrDrawStream* stream, uint32_t image);

// Returns the table of the stream's ramp `ramp`, which a ramp that an executor holds may be found by.
const PrDrawRampTable* prDrawStreamRampTable(const PrDrawStream* stream, uint32_t ramp);

// Returns the color of the stream's ramp `ramp` at `t`, premultiplied.
PrColor prDrawStreamRampColor(const PrDrawStream* stream, uint32_t ramp, float t);

// Returns the bytes of an instance of a run of `program` as written: a Solid, Glyph or Image instance
// (PrDrawStreamInstanceSolid and the others), or a whole one.
uint32_t prDrawStreamInstanceBytes(PrDrawStreamProgram program);

// Reads the instance at `at` of a run of `program`, as written, whole into `out`.
void prDrawStreamInstanceRead(PrDrawStreamProgram program, const uint8_t* at, PrDrawStreamInstanceQuad* out);

// Writes the instances of pass `pass` in the order of its runs, each run's in its program's form
// (prDrawStreamInstanceBytes) from a multiple of 16 bytes, into `out`, which has room for the pass's instanceBytes, and
// each run's first byte into `firsts`, by run. They name their records by byte offset from the pass's recordBase. A
// Solid instance in a Glyph run reads `white`, a texture of one opaque white texel. A cell cover gets its texture's
// extent in cells, and names textures[t] for the pass's coverage texture t, or keeps t plus one where `textures` is
// null.
void prDrawStreamWriteInstances(const PrDrawStream* stream, uint32_t pass, uint32_t white,
    const uint32_t* PR_NULLABLE textures, uint8_t* out, uint32_t* firsts);

// Where an executor holds a stream's image for its paints' records (prDrawStreamWriteRecords): the handle that names
// its texture, the part of that texture, in its coordinates from 0 to 1, that the records' points from 0 to 1 map to,
// and whether the texture holds straight alpha, which the paints premultiply after one tap
// (kPrDrawStreamSampleStraight).
typedef struct PrDrawStreamImagePlace {
    PrRect rect;
    uint32_t texture;
    bool straight;
} PrDrawStreamImagePlace;

// Writes the records of pass `pass` into `out`, which has room for its recordBytes. Its Image paints' records are of
// images[k] for the pass's image k, and its Ramp paints' records name ramps[k] for its ramp k, and their ramp's first
// piece where prDrawStreamWriteRamps writes it; each names k where `images` or `ramps` is null, with its points as the
// stream holds them.
void prDrawStreamWriteRecords(const PrDrawStream* stream, uint32_t pass, const PrDrawStreamImagePlace* PR_NULLABLE images,
    const uint32_t* PR_NULLABLE ramps, uint8_t* out);

// Writes the pieces of the ramps that pass `pass` paints into `pieces`, in the order of its ramps, and their colors,
// premultiplied, into `colors`, which have room for its rampPieceCount and rampColorCount. A piece's first color counts
// from the first written.
void prDrawStreamWriteRamps(const PrDrawStream* stream, uint32_t pass, PrDrawRampPiece* PR_NULLABLE pieces,
    PrColor16* PR_NULLABLE colors);

// Returns the bytes of a cover's record in its pass's records, or zero for a cover that reads none.
uint32_t prDrawStreamCoverBytes(PrDrawStreamCoverRef cover);

// Returns the bytes of a paint's record in its pass's records, or zero for a paint that reads none.
uint32_t prDrawStreamPaintBytes(PrDrawStreamPaintForm paint);

// Writes the coverage of a tile of a path's segments (a cell's record) at each pixel of its cell, `height` rows of
// kPrDrawStreamTileSide, by the even-odd rule if `evenOdd` and the nonzero rule otherwise, as the GPU executor's Tiles
// program computes it.
void prDrawStreamTileCoverage(const float* tile, uint32_t height, bool evenOdd, float* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
