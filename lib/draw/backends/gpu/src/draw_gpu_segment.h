// What the GPU executor derives from a segment of a plan: its instances and records in one buffer of the device, and
// the runs of its instances that one pipeline draws, ordered into pipeline classes. It derives them once for a segment
// id and keeps them while a frame's plan references the segment.

#pragma once

#include "pr/base.h"
#include "pr/draw_plan.h"
#include "pr/draw_renderer.h"
#include "pr/draw_stream.h"
#include "pr/gpu.h"
#include "pr/hash_index.h"
#include "pr/raw_array.h"
#include "pr/texture_flat.h"
#include "pr/texture_ycbcr.h"

#include "draw/backends/gpu/src/draw_gpu_records.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The names of a program's entry points, and the specialization of its pipelines, which draw into an attachment of one
// channel or of color (`single`), of what it draws (`variant`, as kPrDrawStreamImageSingle).
const char* drawGpuProgramVertex(PrDrawStreamProgram p);
const char* drawGpuProgramFragment(PrDrawStreamProgram p);
PrGpuSpecialization drawGpuProgramSpecialization(uint32_t variant, bool single);

// The variants of a program's pipeline: the facts of what it draws, known before drawing, that specialize it.
constexpr uint32_t drawGpuProgramVariants(PrDrawStreamProgram p) {
    return p == PrDrawStreamProgram_Image ? kPrDrawStreamImageVariants : 1;
}

// A run of a segment's instances that one pipeline draws, and on a device of slots one draw binds textures for.
struct DrawGpuRun {
    uint32_t first;             // the byte offset of its first instance in the segment's instances
    uint32_t count;
    PrDrawStreamMode mode;
    PrDrawStreamProgram program;
    uint32_t variant;           // Generic and Read: the variant that draws its instances
    PrDrawStreamKeys keys;
    uint64_t pixels;            // of its instances' boxes within their clips' rectangles
};

// The format of the textures of segments' path tiles: floats, so that a pixel reads the coverage that the Tiles program
// computed, as the programs that compute it in place do, with no rounding between.
constexpr PrGpuFormat kDrawGpuTileFormat = PrGpuFormat_R32F;

// A texture of a segment's path tiles, each in a cell that the Tiles program renders its coverage into, whose red the
// draws read. Its `cells` follow those of the textures before it.
struct DrawGpuCoverageTexture {
    PrGpuTexture texture;
    uint32_t cells;
};

// A segment's derived data. Its records lie in one of the executor's buffers of segments, at `base`.
struct DrawGpuSegment {
    uint64_t id;
    uint32_t store;                      // the buffer of segments that holds its records, or kArrayMissing
    uint64_t base;                       // where its records start in that buffer, a multiple of 16
    uint32_t buffer;                     // the buffer that the frame in hand reads its records from
    RawArray<uint8_t> held;              // its records, until a buffer of segments holds them
    uint64_t bytes;                      // of its records
    uint32_t parts[16];                  // the byte offset of each DrawGpuSegmentPart from `base`
    uint32_t recordBase;                 // what its instances' records' offsets count from (PrDrawStreamPassData)
    uint32_t references;                 // the frames whose latest plan runs it
    uint64_t listed;                     // the executor's prepare that last listed it for its frame
    RawArray<DrawGpuRun> runs;
    RawArray<uint32_t> sampledSlots;    // the slots that Image paints sample, plus one
    RawArray<uint32_t> ramps;           // the places of its ramps in the buffer of ramps (DrawGpuRamps)

    // The textures of its path tiles, whose cells the executor renders once the segment's records are uploaded, each
    // kPrDrawStreamTextureCells of the segment's cells (DrawGpuSegmentPart_Cells) from the one before.
    RawArray<DrawGpuCoverageTexture> coverages;

    // Each image's flat texture, as a 2D texture of color, which the segment holds a reference to where `heldImages`
    // marks it.
    RawArray<PrGpuTexture> images;
    RawArray<bool> heldImages;
    PrDrawImageStats imageReads;         // how its images are read (PrDrawStats::images)
};

// The ramps that segments paint, each once in a buffer of the device under its key (PrDrawRampTable::key), however many
// segments paint it, and freed when none does. The buffer holds kDrawGpuRampBytes for each place, and a copy of it in
// memory, from which a larger buffer is made when the places run out.
struct DrawGpuRamp {
    uint64_t key;
    uint32_t references;            // the segments that paint it, or zero for a free place
};

// The places of the ramps, by key, and their buffer.
struct DrawGpuRamps {
    RawArray<DrawGpuRamp> places;
    KeyIndex keys;
    RawArray<uint8_t> bytes;
    PrGpuBuffer buffer;
    uint32_t capacity;              // the places that the buffer holds
};

// What encoding needs of the device, and scratch that it keeps between segments.
struct DrawGpuEncoder {
    PrGpuDevice* device;
    bool slots;                 // the device reaches textures through slots
    uint32_t white;             // the handle of a texture of one opaque white texel, which a Solid glyph quad reads

    // The flat textures of the images that segments sample through one texture, shared by the segments.
    PrTextureFlats* flats;

    // What encoding a segment works in, kept from segment to segment so that each reuses the storage of the last.
    RawArray<uint32_t> textures;                  // the pass's coverage textures' handles
    RawArray<uint32_t> rampPlaces;                // by the pass's ramp: its place in the buffer of ramps
    RawArray<PrDrawStreamImagePlace> imagePlaces; // by the pass's image: where its paints sample it
    RawArray<uint32_t> firsts;                    // by the pass's run: its first instance's offset in the instances

    // The ramps' places, the first of which is the neutral ramp, of one piece, which an instance of the instance's
    // color paints with in a run of gradients.
    DrawGpuRamps ramps;
};

// Readies the encoder, or frees its scratch. The encoder's flags are set apart.
void drawGpuEncoderInit(DrawGpuEncoder& e, PrGpuDevice* device);
void drawGpuEncoderReset(DrawGpuEncoder& e);

// Derives the data of the draw pass `p` of the plan, its pass of the plan's streams, as a segment into `out`, and
// writes its records to `out.held` as a buffer holds them: its instances in the order of their runs, its ramps' pieces
// and colors, its paths' tiles and cells, whose coverage textures it makes, and its records. Its ramps go into the
// encoder's buffer of ramps. Returns false if the device has no memory for a texture or for that buffer.
bool drawGpuSegmentFromStream(DrawGpuEncoder& e, const PrDrawPlan& plan, const PrDrawPlanPass& p, DrawGpuSegment& out);

// Returns true if the derived segment's records are within their parts: each instance's coverage record, tile, atlas
// page, paint and clip, and each paint's and clip's records, as the shaders read them. `bytes` are the segment's
// records, and `pages` the plan's atlas pages. Assert builds check each segment that they derive.
bool drawGpuSegmentValid(const DrawGpuSegment& s, const uint8_t* bytes, uint32_t pages);

// Writes where the shaders find each part of the segment in a buffer that holds its records from `base`: its offset
// there, but for its records, which its instances name by offset from its recordBase, where they would start.
void drawGpuSegmentPlace(const DrawGpuSegment& s, uint64_t base, PrDrawStreamUint4* parts);

// Frees the segment's data, but for its records in a buffer of segments, which the executor holds, and drops its ramps
// and the flat textures of its images.
void drawGpuSegmentRelease(DrawGpuEncoder& e, DrawGpuSegment& s);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
