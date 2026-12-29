// The GPU executor: runs plans on a lib/gpu device.
//
// Segments. What the executor derives from a draw pass's pass of the streams (draw_gpu_segment.h) lives in a buffer of
// the device under the pass's id, shared by the frames whose latest plan draws it, and freed when none does. Each of
// its runs is one draw, with its placement and slot bindings in the push data, so a steady frame uploads nothing for
// its segments; it writes only the frame's small tables (views, slots, steps) into the command buffer's stream.
//
// Surfaces. The target's passes draw into the caller's pass. A Beneath surface is the host's texture. Every other
// surface takes a texture from a pool that every frame shares: a Transient surface from its first pass to its last
// reader, which the frame holds until it is prepared again, since its Render passes may read it, and a Kept surface
// under its key, which the frame holds until a plan releases the key, so that contents kept for one frame cost no more
// than drawing them in a transient surface. Small transient surfaces whose single pass can move are packed into shared
// textures: such a pass runs just before the first pass that needs its surface, and the moved passes of one depth in a
// chain of moved passes share one texture and one render pass. A pass that reads a moved pass's surface moves with it
// whatever its size, so that the chains of a filter's steps run together, each depth of every chain at once, rather
// than each chain before the pass that reads its end.
//
// Passes. A Draw pass is a render pass over its surface's texture, which draws its segment's runs of instances in
// order, each of one mode and program with one pipeline. A Step pass is a render pass that draws the step's box with
// the step's entry point. A Copy pass copies texels. Every texture rests in the accesses of fragment reads between
// passes, since only fragment shaders read textures: a barrier into vertex reads would hold the next pass for the one
// before it to finish.

#include "draw/backends/gpu/src/draw_gpu_executor.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/hash_index.h"
#include "pr/image_process.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/rect_pack.h"
#include "pr/sort.h"

#include "draw/backends/gpu/src/draw_gpu_segment.h"
#if defined(PR_DRAW_GPU_HAS_BINDLESS)
#include "draw/backends/gpu/src/kDrawGpuProgramShaders.h"
#endif
#if defined(PR_DRAW_GPU_HAS_SLOTS)
#include "draw/backends/gpu/src/kDrawGpuProgramSlotShaders.h"
#endif

namespace pr_impl {

namespace {

// The root data and the records that the executor writes are what the shaders read, on every target, unless they
// compile for none.
#define PR_DRAW_GPU_CHECK_LIBRARY(Library) \
    static_assert(Library##PushBytes == 0 || sizeof(DrawGpuPush) == Library##PushBytes); \
    static_assert(Library##UniformBytes == 0 || sizeof(DrawGpuUniforms) == Library##UniformBytes);
#define PR_DRAW_GPU_RECORD(Library, Record) \
    static_assert(Library##PushBytes == 0 || Library##RecordBytes(#Record) == sizeof(Record), #Record);
#if defined(PR_DRAW_GPU_HAS_BINDLESS)
#define PR_DRAW_GPU_RECORD_BINDLESS(Record) PR_DRAW_GPU_RECORD(kDrawGpuProgramShaders, Record)
PR_DRAW_GPU_CHECK_LIBRARY(kDrawGpuProgramShaders)
PR_DRAW_GPU_RECORDS(PR_DRAW_GPU_RECORD_BINDLESS)
#undef PR_DRAW_GPU_RECORD_BINDLESS
#endif
#if defined(PR_DRAW_GPU_HAS_SLOTS)
#define PR_DRAW_GPU_RECORD_SLOTS(Record) PR_DRAW_GPU_RECORD(kDrawGpuProgramSlotShaders, Record)
PR_DRAW_GPU_CHECK_LIBRARY(kDrawGpuProgramSlotShaders)
PR_DRAW_GPU_RECORDS(PR_DRAW_GPU_RECORD_SLOTS)
#undef PR_DRAW_GPU_RECORD_SLOTS
#endif
#undef PR_DRAW_GPU_CHECK_LIBRARY
#undef PR_DRAW_GPU_RECORD

// How a pipeline of a program composites what it draws: blended over the destination, added, replacing it, or by
// reading it from the target or from the pass's snapshot, as the Read program does. Each program has a pipeline of each
// that it draws with.
enum : uint8_t {
    DrawGpuEpilogue_Over,
    DrawGpuEpilogue_Add,
    DrawGpuEpilogue_Replace,
    DrawGpuEpilogue_Read,
    DrawGpuEpilogue_Snapshot,
    DrawGpuEpilogue_Count,
};
typedef uint8_t DrawGpuEpilogue;

// A pipeline that the executor draws with: a program's variant (drawGpuProgramVariants) with an epilogue, or the step
// program specialized by a kind of head (DrawGpuStepHead), whose program is PrDrawStreamProgram_Count: the epilogue in
// bits 0 to 2, the program from bit 3 and the variant from bit 8.
typedef uint32_t DrawGpuPipe;
constexpr uint32_t kDrawGpuPipeProgramShift = 3;
constexpr uint32_t kDrawGpuPipeVariantShift = 8;
static_assert(PrDrawStreamProgram_Count < 32 && DrawGpuEpilogue_Count <= 8);

DrawGpuPipe programPipe(PrDrawStreamProgram program, uint32_t variant, uint32_t epilogue) {
    return program << kDrawGpuPipeProgramShift | variant << kDrawGpuPipeVariantShift | epilogue;
}

DrawGpuPipe stepPipe(DrawGpuStepHead head) {
    return uint32_t(PrDrawStreamProgram_Count) << kDrawGpuPipeProgramShift | head << kDrawGpuPipeVariantShift;
}

PrDrawStreamProgram pipeProgram(DrawGpuPipe pipe) {
    return PrDrawStreamProgram((pipe >> kDrawGpuPipeProgramShift) & 31);
}

uint32_t pipeVariant(DrawGpuPipe pipe) {
    return pipe >> kDrawGpuPipeVariantShift;
}

uint32_t pipeEpilogue(DrawGpuPipe pipe) {
    return pipe & 7;
}

bool pipeIsStep(DrawGpuPipe pipe) {
    return pipeProgram(pipe) == PrDrawStreamProgram_Count;
}

// The pipeline that draws what `pipe` draws while `pipe` compiles: the generic program's, which reads the instances of
// every program and finds the same pixels, for Solid, Glyph, Image and Generic's variants; Read's variant zero for
// Read's others; and `pipe` itself for any other, which a frame cannot draw without.
DrawGpuPipe essentialPipe(DrawGpuPipe pipe) {
    switch (pipeProgram(pipe)) {
        case PrDrawStreamProgram_Solid:
        case PrDrawStreamProgram_Glyph:
        case PrDrawStreamProgram_Image:
        case PrDrawStreamProgram_Generic: return programPipe(PrDrawStreamProgram_Generic, 0, pipeEpilogue(pipe));
        case PrDrawStreamProgram_Read: return programPipe(PrDrawStreamProgram_Read, 0, pipeEpilogue(pipe));
        default: return pipe;
    }
}

// The statistics that the executor keeps of its pipelines, by what they draw (PrDrawPipelineStats): each program's
// blended, added and replacing, then the Read program's, then the step program's, by its heads, as the step pipes.
constexpr uint32_t kDrawGpuStatRead = uint32_t(PrDrawStreamProgram_Count) * DrawGpuEpilogue_Read;
constexpr uint32_t kDrawGpuStatSteps = kDrawGpuStatRead + 1;
constexpr uint32_t kDrawGpuStats = kDrawGpuStatSteps + DrawGpuStepHead_Count;
static_assert(kDrawGpuStats <= uint32_t(kPrDrawStatsMaxPipelines));
constexpr const char* kProgramStatNames[PrDrawStreamProgram_Count][DrawGpuEpilogue_Read] = {
    {"solid", "add solid", "replace solid"},
    {"glyph", "add glyph", "replace glyph"},
    {"image", "add image", "replace image"},
    {"generic", "add generic", "replace generic"},
    {"read", "read", "read"},
};
constexpr const char* kStepStatNames[DrawGpuStepHead_Count] = {
    "step point", "step blur", "step reduce", "step expand", "step offset", "step morphology", "step convolution",
    "step turbulence", "step pad", "step displacement", "step lighting",
};

uint32_t statOf(DrawGpuPipe pipe) {
    if (pipeIsStep(pipe))
        return kDrawGpuStatSteps + pipeVariant(pipe);
    uint32_t program = pipeProgram(pipe);
    uint32_t epilogue = pipeEpilogue(pipe);
    if (epilogue >= DrawGpuEpilogue_Read)
        return kDrawGpuStatRead;
    return program * DrawGpuEpilogue_Read + epilogue;
}

const char* statName(uint32_t stat) {
    if (stat < kDrawGpuStatRead)
        return kProgramStatNames[stat / DrawGpuEpilogue_Read][stat % DrawGpuEpilogue_Read];
    if (stat == kDrawGpuStatRead)
        return "read";
    return kStepStatNames[stat - kDrawGpuStatSteps];
}

// The pipelines of one attachment format, by DrawGpuPipe, each made deferred once a plan draws with it, so that those
// that a frame asks for compile together.
struct DrawGpuFormatPipes {
    PrGpuFormat format;
    RawArray<DrawGpuPipe> pipes;
    KeyIndex index;
    RawArray<PrGpuPipeline> pipelines;
    RawArray<bool> ready;

    // The place of a pipe among the format's, which it takes if it has none.
    uint32_t at(DrawGpuPipe pipe) {
        uint32_t found = index.find(pipe, [&](uint32_t k) { return uint64_t(pipes.data[k]); });
        if (found != kHashMissing)
            return found;
        index.insert(pipe, pipes.count);
        pipes.push(pipe);
        pipelines.push(PrGpuPipeline{});
        ready.push(false);
        return pipes.count - 1;
    }
};

// The pipelines that a plan draws with into attachments of one format.
struct DrawGpuNeeds {
    PrGpuFormat format;
    RawArray<DrawGpuPipe> pipes;
};

// The granularity of a pooled texture's size, and the prepares that an idle pooled texture survives.
constexpr uint32_t kPoolGranule = 64;
constexpr uint64_t kPoolIdlePrepares = 8;

// The transparent texels around a surface whose texture has a gutter: each surface in a shared texture, and every other
// that a step reads at other pixels than its own and whose texture need not be exactly its box, so that steps read it
// past its box through the sampler (draw_gpu_programs.slang's steps).
constexpr int32_t kGutter = 1;

PrUVec2 withGutter(PrUVec2 extent) {
    return PrUVec2{extent.x + 2 * kGutter, extent.y + 2 * kGutter};
}

// The side of a texture that packs small surfaces, and the most texels of a surface that it packs.
constexpr uint32_t kPackSize = 2048;
constexpr uint64_t kPackMaxTexels = 256 * 256;

// A position after every pass of a prepare: the Render passes.
constexpr uint32_t kRenderPosition = 0xffffffffu;

// A texture of the pool, which a frame holds from its prepare to its next.
struct DrawGpuPooled {
    PrGpuTexture texture;
    PrUVec2 extent;
    PrGpuFormat format;
    bool exact;
    bool mipmapped;
    uint64_t lastUsed;
    const void* PR_NULLABLE owner;  // the frame that holds it
    uint32_t busyUntil;             // the owner's last position that uses it
    uint32_t candidate;             // its place among the pool's candidates, or kArrayMissing while a frame keeps it
};

// A texture kept under a frame's Kept surface's key.
struct DrawGpuKeyed {
    uint64_t key;
    PrGpuTexture texture;
    PrUVec2 extent;
    PrGpuFormat format;
    uint8_t levels;
    bool gutter;                    // holds the surface's box kGutter texels in, with transparency around it
    uint32_t pooled;                // its texture's place in the pool, which the frame owns while it keeps it
};

// A frame's kept textures, by key.
struct DrawGpuKept {
    RawArray<DrawGpuKeyed> textures;
    HashIndex index;
};

// An atlas page's texture, by the page's id.
struct DrawGpuPage {
    uint32_t id;
    PrGpuTexture texture;
    PrUVec2 extent;
    bool seen;
};

struct DrawGpuExecutor;

// A buffer of the records of segments (DrawGpuSegment::store), made for the segments that one prepare derived, and the
// bytes that segments still hold in it.
struct DrawGpuStore {
    PrGpuBuffer buffer;
    uint64_t size;
    uint64_t used;                  // the bytes from its start that records took, live or dead
    uint64_t live;
};

// A buffer of segments whose live records are below this part of what it used is compacted.
constexpr uint64_t kCompactRatio = 4;

// The least size of a buffer of segments. Prepares append their segments' records to the newest buffer while they fit,
// so that a prepare that derives a few segments makes no buffer.
constexpr uint64_t kStoreMinBytes = 1 << 20;

// What the executor knows of a surface of the plan that it prepares.
struct DrawGpuSurface {
    PrGpuTexture texture;
    PrIVec2 at;                     // the texel of the box's top left
    PrUVec2 size;                   // the texture's extent
    PrGpuFormat format;
    uint32_t pack;                  // the shared texture that holds it, plus one, or zero
    uint32_t first;                 // positions of its first use and last use in the order of passes
    uint32_t last;
    uint32_t lastDraw;              // the plan's last pass that draws it, plus one, or zero
    uint32_t writers;               // the plan's passes that draw it
    bool sampled;                   // an Image paint samples it
    bool gathered;                  // a step reads it at other pixels than its own
    bool hostDrawn;                 // the host draws into it (PrDrawPassFlag_Beneath), from its texture's origin
    bool gutter;                    // its texture holds kGutter transparent texels around its box
};

// A shared texture of small surfaces.
struct DrawGpuPack {
    PrUVec2 extent;
    PrGpuFormat format;
    uint32_t first;
    uint32_t last;
    uint32_t pooled;
};

// What scheduling knows of a pass, at its place in the plan's order.
struct DrawGpuPlace {
    uint32_t level;                 // its depth in the chains of moved passes that read one another, from zero
    uint32_t until;                 // the place before which it runs
    bool moves;
    bool shares;                    // its surface is packed with others into a shared texture
};

// A step that the executor computes before a step pass of the plan (addPrePasses), in a render pass of its own into a
// texture that the frame takes for that pass alone, at the gutter's offset.
struct DrawGpuPrePass {
    uint32_t step;                  // in the frame's steps
    PrGpuTexture texture;
    PrGpuFormat format;
};

// A segment that the executor derived, by its id.
struct DrawGpuSegmentKey {
    uint64_t id;
};

// The textures that a draw reads on a device of slots, as the slots hold them: each zero where it reads none. A view is
// the plan's view plus one, with kBoundView set, and bound with the texture of the view under it (bindView).
struct DrawGpuBound {
    uint32_t paint;
    uint32_t sampler;
    uint32_t covers[kPrDrawStreamCovers];
};

constexpr uint32_t kBoundView = 0x80000000u;

// A draw of a pass: a run of its segment's instances, which one pipeline draws in one call, and on a device of slots,
// with one binding of the textures.
struct DrawGpuDraw {
    PrDrawStreamMode mode;
    PrDrawStreamProgram program;
    uint32_t variant;
    DrawGpuBound bound;
    uint32_t placement;             // of its pass's segment, in the frame's placements
    uint32_t first;                 // the byte offset of its first instance in the segment's instances
    uint32_t count;
    uint64_t pixels;
};

// What a span of a prepare's work was for: a surface's cause, or kTimedData for the frame's data. A span that holds
// several surfaces' passes has an entry for each.
struct DrawGpuTimed {
    uint32_t span;                  // the index of its time (prGpuCommandsBeginSpan)
    PrDrawSurfaceCause cause;
};

constexpr PrDrawSurfaceCause kTimedData = PrDrawSurfaceCause_Count;

struct DrawGpuFrame {
    PrDrawExecutorFrame base;
    DrawGpuExecutor* executor;
    DrawGpuKept kept;
    RawArray<DrawGpuSegmentKey> segments;   // the segments that its latest plan runs
    RawArray<DrawGpuSegmentKey> previous;   // those of its last plan, until the prepare in hand takes its own
    RawArray<DrawGpuSurface> surfaces;
    RawArray<DrawGpuPack> packs;
    RawArray<uint32_t> order;       // the plan's prepare passes, in the order that they run
    RawArray<DrawGpuView> views;
    RawArray<DrawGpuView> slotViews; // the view that each of the plan's slots names
    RawArray<DrawGpuStep> steps;     // the plan's steps, then those of its prepasses
    RawArray<DrawGpuPrePass> prePasses;
    RawArray<uint32_t> passPre;      // by the plan's passes: its first prepass and the end of its prepasses
    RawArray<uint32_t> passPreEnd;
    uint32_t emptyView;                    // the view that heads read in place of none, plus one, or zero
    RawArray<float> stepData;              // the plan's step data, and the noise of its Turbulence steps
    RawArray<DrawGpuPageView> pages;       // the blank texture, then each page's
    RawArray<DrawGpuPlacement> placements; // the segment of each pass that draws, where it lies
    RawArray<uint64_t> placementIds;       // the id of each placement's segment
    RawArray<DrawGpuDraw> draws;           // each pass's draws, in the order that they run
    RawArray<uint32_t> passDraws;          // by the plan's passes: its first draw, and after the last its draws' end
    DrawGpuUniforms uniforms;
    PrGpuBuffer data;
    uint64_t dataOffset;
    bool prepared;
    PrStatus status;                // what went wrong in the prepare in hand, or Ok
    uint64_t planId;                // the last plan prepared, whose page changes are uploaded
    uint64_t gatheredPlan;          // the plan whose draws the frame holds, and the executor's `stored` then
    uint64_t gatheredStored;
    RawArray<DrawGpuNeeds> needs;   // the pipelines that it cannot draw without
    RawArray<DrawGpuNeeds> asks;    // the pipelines that it draws with once they compile, and with others until then
    uint64_t drawable;              // the last plan whose pipelines were found to draw, or zero
    PrDrawStats stats;
    RawArray<DrawGpuTimed> timed;   // the spans of the prepare in hand, while it times its work
};

struct DrawGpuExecutor {
    PrDrawExecutor base;
    PrGpuShaderLibrary* library;
    PrDrawGpuReferenceFlags reference;
    bool slots;
    bool targetReads;
    bool orderedReads;
    bool pipelineWait;                      // the device waits for a deferred pipeline (PrGpuFeatureFlag_PipelineWait)
    bool genericOnly;                       // every draw is the generic program's (PrDrawGpuReferenceFlag_Generic)
    PrGpuPipeline tiles;                    // the Tiles program's pipeline, made for the first segment of cells
    PrGpuTexture white;                     // one opaque white texel, which a Solid instance of a Glyph run reads
    PrGpuTexture blank;
    uint32_t samplers[kPrDrawStreamSamplers];
    RawArray<DrawGpuFormatPipes> pipes;
    RawArray<DrawGpuSegment> segments;
    KeyIndex segmentIds;
    RawArray<DrawGpuStore> stores;
    uint32_t openStore;               // the buffer that prepares append records to, or kArrayMissing
    RawArray<uint8_t> records;        // the records of the segments that the prepare in hand stores
    RawArray<PrByteView> streamParts; // the records of the segments that the prepare in hand streams
    RawArray<uint64_t> streamOffsets;
    RawArray<uint32_t> moving;      // the segments that the prepare in hand moves out of buffers it compacts
    uint64_t stored;                // counts the buffers of segments made, each of which moves or places segments

    // The textures of surfaces, and the places in it that a surface may take a texture from: all but those that frames
    // keep for their Kept surfaces, of which a frame may keep any number, and those that hold no texture.
    RawArray<DrawGpuPooled> pool;
    RawArray<uint32_t> candidates;
    RawArray<uint32_t> emptySlots;

    RawArray<DrawGpuPage> pages;
    uint64_t prepares;
    DrawGpuEncoder encoder;
    PrRectPack* packer;
    uint64_t encodedBytes;          // the bytes of segments that the prepare in hand stored
};

// ---------------------------------------------------------------------------------------------------------------------
// Formats and textures

PrGpuFormat targetFormat(PrPixelFormat format) {
    PrGpuFormat f = prGpuFormatFromPixelFormat(format);
    return f != PrGpuFormat_None ? f : PrGpuFormat_Rgba8;
}

PrGpuFormat surfaceFormat(const PrDrawPlan* plan, const PrDrawPlanSurface& s) {
    switch (s.format) {
        case PrDrawSurfaceFormat_Color8: return PrGpuFormat_Rgba8;
        case PrDrawSurfaceFormat_ColorF16: return PrGpuFormat_Rgba16F;
        case PrDrawSurfaceFormat_AlphaF16: return PrGpuFormat_R16F;
        case PrDrawSurfaceFormat_Coverage8: return PrGpuFormat_R8;
        default: return targetFormat(plan->format);
    }
}

bool isSingle(PrGpuFormat format) {
    return format == PrGpuFormat_R8 || format == PrGpuFormat_R16F;
}

PrUVec2 boxExtent(PrIRect box) {
    return PrUVec2{prIRectWidth(box), prIRectHeight(box)};
}

uint64_t textureBytes(PrUVec2 extent, PrGpuFormat format, bool mipmapped) {
    uint64_t level = uint64_t(extent.x) * extent.y * prGpuFormatBlock(format).bytes;
    return mipmapped ? level + level / 3 : level;
}

PrGpuTexture createTexture(PrGpuDevice* device, PrUVec2 extent, PrGpuFormat format, bool mipmapped, const char* name) {
    PrGpuTextureDesc desc = prGpuTextureDesc2d(format, extent,
        PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
    desc.name = name;
    if (mipmapped)
        desc.levels = prGpuMipLevels(extent);
    PrGpuTexture texture{};
    if (extent.x == 0 || extent.y == 0 || prGpuTextureCreate(device, &desc, &texture) != PrStatus_Ok)
        return PrGpuTexture{};
    return texture;
}

void addCandidate(DrawGpuExecutor* x, uint32_t pooled) {
    x->pool.data[pooled].candidate = x->candidates.count;
    x->candidates.push(pooled);
}

void removeCandidate(DrawGpuExecutor* x, uint32_t pooled) {
    uint32_t at = x->pool.data[pooled].candidate;
    uint32_t moved = x->candidates.last();
    x->candidates.data[at] = moved;
    x->pool.data[moved].candidate = at;
    x->candidates.pop();
    x->pool.data[pooled].candidate = kArrayMissing;
}

// Takes a pooled texture for a frame from `first` to `last`, of at least `extent` (exactly, if `exact`), and returns
// its index in the pool, or kArrayMissing if the device cannot create one.
uint32_t takePooled(DrawGpuExecutor* x, const void* owner, PrUVec2 extent, PrGpuFormat format, bool exact,
        bool mipmapped, uint32_t first, uint32_t last) {
    exact = exact || mipmapped;
    uint32_t best = kArrayMissing;
    uint64_t granted = uint64_t(alignUp(extent.x, kPoolGranule)) * alignUp(extent.y, kPoolGranule);
    for (uint32_t i : x->candidates) {
        const DrawGpuPooled& p = x->pool.data[i];
        bool free = p.owner == nullptr || (p.owner == owner && p.busyUntil < first);
        if (!free || p.format != format || p.exact != exact || p.mipmapped != mipmapped || p.extent.x < extent.x ||
                p.extent.y < extent.y || (exact && (p.extent.x != extent.x || p.extent.y != extent.y)))
            continue;
        // A pass clears and stores its whole attachment, so a texture much larger than the surface costs more than a
        // new one.
        uint64_t area = uint64_t(p.extent.x) * p.extent.y;
        if (area > 2 * granted)
            continue;
        if (best == kArrayMissing || area < uint64_t(x->pool.data[best].extent.x) * x->pool.data[best].extent.y)
            best = i;
    }
    if (best == kArrayMissing) {
        PrUVec2 size = exact ? extent : PrUVec2{alignUp(extent.x, kPoolGranule), alignUp(extent.y, kPoolGranule)};
        PrGpuTexture texture = createTexture(x->base.device, size, format, mipmapped, "draw surface");
        if (texture.id == 0)
            return kArrayMissing;
        DrawGpuPooled added{
            .texture = texture,
            .extent = size,
            .format = format,
            .exact = exact,
            .mipmapped = mipmapped,
        };
        if (x->emptySlots.count != 0) {
            best = x->emptySlots.last();
            x->emptySlots.pop();
            x->pool.data[best] = added;
        } else {
            best = x->pool.count;
            x->pool.push(added);
        }
        addCandidate(x, best);
    }
    DrawGpuPooled& p = x->pool.data[best];
    p.owner = owner;
    p.busyUntil = last;
    p.lastUsed = x->prepares;
    return best;
}

void returnPooled(DrawGpuExecutor* x, const void* owner) {
    for (DrawGpuPooled& p : x->pool) {
        if (p.owner == owner)
            p.owner = nullptr;
    }
}

void trimPool(DrawGpuExecutor* x) {
    for (uint32_t i = 0; i < x->pool.count; ++i) {
        DrawGpuPooled& p = x->pool.data[i];
        if (p.texture.id != 0 && p.owner == nullptr && x->prepares - p.lastUsed > kPoolIdlePrepares) {
            prGpuTextureRelease(x->base.device, p.texture);
            removeCandidate(x, i);
            p = DrawGpuPooled{};
            x->emptySlots.push(i);
        }
    }
}

uint32_t keyedIndex(const DrawGpuKept& kept, uint64_t key) {
    uint32_t at = kept.index.find(KeyIndex::hashOf(key), [&](uint32_t i) { return kept.textures.data[i].key == key; });
    return at != kHashMissing ? at : kArrayMissing;
}

// Returns the texture of a frame's Kept surface to the pool, where another surface may take it once the commands that
// the frame recorded so far run.
void returnKept(DrawGpuExecutor* x, const DrawGpuKeyed& k) {
    DrawGpuPooled& p = x->pool.data[k.pooled];
    PR_ASSERT(p.texture.id == k.texture.id);
    p.owner = nullptr;
    p.lastUsed = x->prepares;
    addCandidate(x, k.pooled);
}

// Returns the kept texture at `at` to the pool and forgets it.
void forgetKept(DrawGpuExecutor* x, DrawGpuKept& kept, uint32_t at) {
    returnKept(x, kept.textures.data[at]);
    uint32_t last = kept.textures.count - 1;
    kept.index.erase(KeyIndex::hashOf(kept.textures.data[at].key), at);
    if (at != last) {
        kept.index.relocate(KeyIndex::hashOf(kept.textures.data[last].key), last, at);
        kept.textures.data[at] = kept.textures.data[last];
    }
    kept.textures.pop();
}

void releaseKeyed(DrawGpuExecutor* x, DrawGpuKept& kept, const uint64_t* keys, uint32_t count) {
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t at = keyedIndex(kept, keys[k]);
        if (at != kArrayMissing)
            forgetKept(x, kept, at);
    }
}

// Returns the texture kept under the key, which the frame holds until a plan releases the key, or zero. A surface that
// the plan draws keeps the texture that its key holds, and what the texture holds where the plan's passes do not clear
// it, if the texture fits it; otherwise it takes one from the pool.
DrawGpuKeyed keyedTexture(DrawGpuExecutor* x, DrawGpuKept& kept, const PrDrawPlanSurface& s, PrGpuFormat format, bool exact,
        bool gathered) {
    uint32_t at = keyedIndex(kept, s.key);
    bool mipmapped = (s.flags & PrDrawSurfaceFlag_Mipmapped) != 0;
    bool drawn = (s.flags & PrDrawSurfaceFlag_Drawn) != 0;
    // A texture made for a surface that a step gathers has a gutter, which it keeps while it holds the key, since its
    // texels stay where they are from one frame to the next.
    bool gutter = gathered && !exact && !mipmapped;
    PrUVec2 extent = boxExtent(s.box);
    if (at != kArrayMissing) {
        const DrawGpuKeyed& k = kept.textures.data[at];
        PrUVec2 needs = k.gutter ? withGutter(extent) : extent;
        bool fits = k.format == format && (k.levels > 1) == mipmapped && k.extent.x >= needs.x && k.extent.y >= needs.y;
        if (exact)
            fits = fits && !k.gutter && k.extent.x == extent.x && k.extent.y == extent.y;
        if (!drawn || fits)
            return k;
        forgetKept(x, kept, at);
    }
    if (!drawn)
        return DrawGpuKeyed{};
    // A kept texture is held apart from the frame's transient ones, by the frame's list of them, through every pass.
    uint32_t pooled =
        takePooled(x, &kept, gutter ? withGutter(extent) : extent, format, exact, mipmapped, 0, 0xffffffffu);
    if (pooled == kArrayMissing)
        return DrawGpuKeyed{};
    removeCandidate(x, pooled);
    const DrawGpuPooled& p = x->pool.data[pooled];
    DrawGpuKeyed k{
        .key = s.key,
        .texture = p.texture,
        .extent = p.extent,
        .format = format,
        .levels = mipmapped ? prGpuMipLevels(p.extent) : uint8_t(1),
        .gutter = gutter,
        .pooled = pooled,
    };
    kept.index.insert(KeyIndex::hashOf(s.key), kept.textures.count);
    kept.textures.push(k);
    return k;
}

// ---------------------------------------------------------------------------------------------------------------------
// Pipelines and segments

PrGpuPipeline createPipeline(DrawGpuExecutor* x, PrGpuFormat format, DrawGpuPipe pipe) {
    PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(x->library);
    uint32_t epilogue = DrawGpuEpilogue_Replace;
    if (pipeIsStep(pipe)) {
        desc.vertex = "vertexSteps";
        desc.fragment = "drawSteps";
        // Whether the attachment holds alpha alone as word 1, and the kind of head as word 2 (draw_gpu_programs.slang's
        // alphaTarget and programVariant).
        desc.specialization = PrGpuSpecialization{.words = {isSingle(format) ? 1u : 0u, pipeVariant(pipe)}, .count = 2};
    } else {
        epilogue = pipeEpilogue(pipe);
        PrDrawStreamProgram program = pipeProgram(pipe);
        desc.vertex = drawGpuProgramVertex(program);
        desc.fragment = drawGpuProgramFragment(program);
        desc.specialization = drawGpuProgramSpecialization(pipeVariant(pipe), isSingle(format));
        if (epilogue == DrawGpuEpilogue_Snapshot)
            desc.fragment = "drawReadSnapshot";
    }
    desc.topology = PrGpuTopology_TriangleStrip;
    desc.formats.colorCount = 1;
    desc.formats.color[0] = format;
    if (epilogue == DrawGpuEpilogue_Over)
        desc.blend[0] = prGpuBlendPremultiplied();
    else if (epilogue == DrawGpuEpilogue_Add)
        desc.blend[0] = prGpuBlendAdditive();
    desc.readsTarget = epilogue == DrawGpuEpilogue_Read;
    desc.deferred = true;
    desc.name = "draw";
    PrGpuPipeline pipeline{};
    prGpuPipelineCreateGraphics(x->base.device, &desc, &pipeline);
    return pipeline;
}

// Returns the pipelines of an attachment format.
DrawGpuFormatPipes& formatPipes(DrawGpuExecutor* x, PrGpuFormat format) {
    for (DrawGpuFormatPipes& p : x->pipes) {
        if (p.format == format)
            return p;
    }
    x->pipes.push(DrawGpuFormatPipes{.format = format});
    return x->pipes.last();
}

// Asks for a pipeline that draws into an attachment of the format, if it has not.
void askPipeline(DrawGpuExecutor* x, DrawGpuFormatPipes& p, DrawGpuPipe pipe) {
    uint32_t at = p.at(pipe);
    if (p.pipelines.data[at].id == 0)
        p.pipelines.data[at] = createPipeline(x, p.format, pipe);
}

// Returns the state of a pipeline that draws into an attachment of the format, Failed if it was not made. One that
// failed is released, to be asked for again by the next plan that draws with it (askPipelines).
PrGpuPipelineState pipeState(DrawGpuExecutor* x, DrawGpuFormatPipes& p, DrawGpuPipe pipe) {
    uint32_t at = p.at(pipe);
    if (p.ready.data[at])
        return PrGpuPipelineState_Ready;
    if (p.pipelines.data[at].id == 0)
        return PrGpuPipelineState_Failed;
    PrGpuPipelineState state = prGpuPipelineState(x->base.device, p.pipelines.data[at]);
    if (state == PrGpuPipelineState_Ready)
        p.ready.data[at] = true;
    if (state == PrGpuPipelineState_Failed) {
        PR_ASSERT(false && "the GPU executor's pipelines compile on every device that it runs on");
        prGpuPipelineRelease(x->base.device, p.pipelines.data[at]);
        p.pipelines.data[at] = PrGpuPipeline{};
    }
    return state;
}

// Returns Ok if `pipe` can draw into an attachment of the format. A pipeline that compiles is waited for if `wait`;
// otherwise the call returns Pending. Returns NotSupported for a pipeline that failed.
PrStatus pipeDraws(DrawGpuExecutor* x, DrawGpuFormatPipes& p, DrawGpuPipe pipe, bool wait) {
    PrGpuPipelineState state = pipeState(x, p, pipe);
    if (state == PrGpuPipelineState_Compiling && wait) {
        prGpuPipelineWait(x->base.device, p.pipelines.data[p.at(pipe)]);
        state = pipeState(x, p, pipe);
    }
    if (state == PrGpuPipelineState_Ready)
        return PrStatus_Ok;
    return state == PrGpuPipelineState_Compiling ? PrStatus_Pending : PrStatus_NotSupported;
}

// Returns the pipeline that draws `pipe` into an attachment of the format, which pipeDraws found ready. One that is not
// sets the frame's status to NotSupported, and draws nothing.
PrGpuPipeline readyPipeline(DrawGpuExecutor* x, DrawGpuFrame* f, DrawGpuFormatPipes& p, DrawGpuPipe pipe) {
    if (pipeState(x, p, pipe) == PrGpuPipelineState_Ready)
        return p.pipelines.data[p.at(pipe)];
    f->status = PrStatus_NotSupported;
    return PrGpuPipeline{};
}

uint32_t segmentIndex(const DrawGpuExecutor* x, uint64_t id) {
    uint32_t at = x->segmentIds.index.find(KeyIndex::hashOf(id), [&](uint32_t i) {
        return x->segments.data[i].id == id;
    });
    return at != kHashMissing ? at : kArrayMissing;
}

// Drops a segment's records from its buffer, which is freed once it holds no segment's.
void dropRecords(DrawGpuExecutor* x, const DrawGpuSegment& s) {
    if (s.store == kArrayMissing)
        return;
    DrawGpuStore& store = x->stores.data[s.store];
    store.live -= s.bytes;
    if (store.live != 0)
        return;
    // A buffer that no segment holds records in is taken again from its start, as uploads into it wait for the work
    // that read it. The open buffer stays open, and one other is kept for when it fills; the rest are released.
    store.used = 0;
    if (s.store == x->openStore)
        return;
    for (uint32_t k = 0; k < x->stores.count; ++k) {
        const DrawGpuStore& other = x->stores.data[k];
        if (k != s.store && k != x->openStore && other.buffer.id != 0 && other.used == 0) {
            prGpuBufferRelease(x->base.device, store.buffer);
            store = DrawGpuStore{};
            return;
        }
    }
}

void eraseSegment(DrawGpuExecutor* x, uint32_t at) {
    x->segmentIds.index.erase(KeyIndex::hashOf(x->segments.data[at].id), at);
    dropRecords(x, x->segments.data[at]);
    drawGpuSegmentRelease(x->encoder, x->segments.data[at]);
    uint32_t last = x->segments.count - 1;
    if (at != last) {
        x->segmentIds.index.relocate(KeyIndex::hashOf(x->segments.data[last].id), last, at);
        x->segments.data[at] = x->segments.data[last];
    }
    x->segments.count = last;
}

// Drops references to segments, and frees those that no frame references.
void releaseKeys(DrawGpuExecutor* x, RawArray<DrawGpuSegmentKey>& keys) {
    for (const DrawGpuSegmentKey& k : keys) {
        uint32_t at = segmentIndex(x, k.id);
        if (at != kArrayMissing && --x->segments.data[at].references == 0)
            eraseSegment(x, at);
    }
    keys.clear();
}

// Drops the frame's references to the segments of its plans.
void releaseSegments(DrawGpuExecutor* x, DrawGpuFrame* f) {
    releaseKeys(x, f->segments);
    releaseKeys(x, f->previous);
}

// Returns a free place for a buffer of segments.
uint32_t freeStore(DrawGpuExecutor* x) {
    for (uint32_t i = 0; i < x->stores.count; ++i) {
        if (x->stores.data[i].buffer.id == 0)
            return i;
    }
    x->stores.push(DrawGpuStore{});
    return x->stores.count - 1;
}

// Puts the records of the segments that the prepare derived into one buffer of the device, made at their size, and
// moves into it the segments of buffers that hold mostly dead records, which the frame alone references. Another
// frame's segments stay where its recorded draws read them. The records arrive as uploads and the moves as device work,
// never as work of the frame's commands, so they run ahead of every command buffer submitted after the prepare, whether
// the host submits or cancels the frame's, and whichever frame's it submits first. Returns false, and keeps no record,
// if the device has no memory for the buffer.
bool storeRecords(DrawGpuExecutor* x, const RawArray<uint32_t>& derived) {
    RawArray<uint8_t>& bytes = x->records;
    bytes.clear();
    for (uint32_t i : derived) {
        DrawGpuSegment& g = x->segments.data[i];
        g.base = alignUp(uint64_t(bytes.count), uint64_t(16));
        const uint32_t from = bytes.count;
        bytes.resize(uint32_t(g.base));
        prMemZero(bytes.data + from, bytes.count - from);
        bytes.append(g.held.data, g.held.count);
    }
    x->encodedBytes += bytes.count;
    // The buffers to compact, and the segments that move out of them.
    RawArray<uint32_t>& moving = x->moving;
    moving.clear();
    for (uint32_t k = 0; k < x->stores.count; ++k) {
        const DrawGpuStore& store = x->stores.data[k];
        if (store.buffer.id == 0 || k == x->openStore || store.live * kCompactRatio >= store.used)
            continue;
        uint32_t from = moving.count;
        bool alone = true;
        for (uint32_t i = 0; i < x->segments.count && alone; ++i) {
            const DrawGpuSegment& s = x->segments.data[i];
            if (s.store != k)
                continue;
            alone = s.references == 1 && s.listed == x->prepares;
            moving.push(i);
        }
        if (!alone)
            moving.count = from;
    }
    // A device that takes no device work keeps the buffers as they are.
    PrGpuCommands* work = moving.count != 0 ? prGpuCommandsBeginDeviceWork(x->base.device) : nullptr;
    if (work == nullptr)
        moving.clear();
    uint64_t size = alignUp(uint64_t(bytes.count), uint64_t(16));
    for (uint32_t i : moving)
        size += x->segments.data[i].bytes;
    if (size == 0)
        return true;
    // The records go after those of the open buffer if they fit, and otherwise into a new one, which is open from then.
    uint32_t store = x->openStore;
    if (store == kArrayMissing || x->stores.data[store].buffer.id == 0 ||
            x->stores.data[store].size - x->stores.data[store].used < size) {
        store = kArrayMissing;
        for (uint32_t k = 0; k < x->stores.count && store == kArrayMissing; ++k) {
            const DrawGpuStore& kept = x->stores.data[k];
            if (k != x->openStore && kept.buffer.id != 0 && kept.used == 0 && kept.size >= size)
                store = k;
        }
    }
    if (store != kArrayMissing) {
        x->openStore = store;
    } else {
        PrGpuBufferDesc desc{
            .size = size > kStoreMinBytes ? size : kStoreMinBytes,
            .usage = x->slots ? PrGpuBufferUsageFlags(PrGpuBufferUsageFlag_Storage) : PrGpuBufferUsageFlags(0),
            .memory = PrGpuMemory_Device,
            .name = "draw segments",
        };
        PrGpuBuffer made{};
        if (prGpuBufferCreate(x->base.device, &desc, &made) != PrStatus_Ok) {
            if (work != nullptr)
                prGpuCommandsEndDeviceWork(work);
            return false;
        }
        store = freeStore(x);
        x->stores.data[store] = DrawGpuStore{.buffer = made, .size = desc.size};
        x->openStore = store;
    }
    ++x->stored;
    const PrGpuBuffer buffer = x->stores.data[store].buffer;
    const uint64_t base = x->stores.data[store].used;
    x->stores.data[store].used = base + size;
    if (bytes.count != 0)
        prGpuBufferUpload(x->base.device, buffer, base, bytes.data, bytes.count);
    for (uint32_t i : derived) {
        DrawGpuSegment& g = x->segments.data[i];
        g.store = store;
        g.base += base;
        g.held.reset();
        x->stores.data[store].live += g.bytes;
    }
    uint64_t at = base + alignUp(uint64_t(bytes.count), uint64_t(16));
    for (uint32_t i : moving) {
        DrawGpuSegment& g = x->segments.data[i];
        prGpuCommandsCopyBuffer(work, x->stores.data[g.store].buffer, g.base, buffer, at, g.bytes);
        dropRecords(x, g);
        g.store = store;
        g.base = at;
        x->stores.data[store].live += g.bytes;
        at += g.bytes;
    }
    if (work != nullptr) {
        prGpuCommandsBufferBarrier(work, buffer, PrGpuAccessFlag_CopyWrite,
            PrGpuAccessFlag_VertexRead | PrGpuAccessFlag_FragmentRead);
        prGpuCommandsEndDeviceWork(work);
    }
    return true;
}

// Renders the coverage of the path tiles of the segments at `derived` into the cells of their coverage textures, as
// device work, which runs ahead of every command buffer submitted after the prepare, from its own stream. Returns false
// if the device takes no work or has no pipeline for it.
bool renderTiles(DrawGpuExecutor* x, const RawArray<uint32_t>& derived) {
    bool tiled = false;
    for (uint32_t i : derived)
        tiled = tiled || x->segments.data[i].coverages.count != 0;
    if (!tiled)
        return true;
    if (x->tiles.id == 0) {
        PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(x->library);
        desc.vertex = "vertexTiles";
        desc.fragment = "drawTiles";
        desc.topology = PrGpuTopology_TriangleStrip;
        desc.formats.colorCount = 1;
        desc.formats.color[0] = kDrawGpuTileFormat;
        desc.name = "draw coverage cells";
        if (prGpuPipelineCreateGraphics(x->base.device, &desc, &x->tiles) != PrStatus_Ok)
            return false;
    }
    PrGpuCommands* work = prGpuCommandsBeginDeviceWork(x->base.device);
    if (work == nullptr)
        return false;
    for (uint32_t i : derived) {
        const DrawGpuSegment& s = x->segments.data[i];
        if (s.coverages.count == 0)
            continue;
        PrGpuBuffer buffer{};
        uint64_t base = 0;
        const PrGpuBufferUsageFlags usage = x->slots ? PrGpuBufferUsageFlag_Storage : 0;
        prMemCopy(prGpuCommandsStream(work, s.bytes, usage, &buffer, &base), s.held.data, size_t(s.bytes));
        for (uint32_t k = 0; k < s.coverages.count; ++k) {
            const DrawGpuCoverageTexture& t = s.coverages.data[k];
            PrGpuTextureDesc desc = prGpuTextureDesc(x->base.device, t.texture);
            prGpuCommandsTextureBarrier(work, t.texture, PrGpuSubresources{}, PrGpuAccessFlag_ShaderRead,
                PrGpuAccessFlag_ColorAttachment);
            PrGpuPassDesc pass = prGpuPassDescColor(t.texture, PrGpuLoad_Keep, PrColor{});
            pass.name = "draw path tiles";
            PrGpuPass* p = prGpuPassBegin(work, &pass);
            float width = float(desc.extent.width);
            float height = float(desc.extent.height);
            prGpuPassSetViewport(p, PrRect{0, 0, width, height}, 0, 1);
            prGpuPassSetScissor(p, PrIRect{0, 0, int32_t(desc.extent.width), int32_t(desc.extent.height)});
            if (x->slots)
                prGpuCommandsSetBuffer(work, 1, buffer, 0);
            // The texture's cells, in one draw.
            prGpuCommandsSetPipeline(work, x->tiles);
            DrawGpuPush push{};
            push.into = PrDrawStreamFloat4{{0, 0, width, height}};
            push.segment = buffer.id;
            push.first = k * kPrDrawStreamTextureCells * uint32_t(sizeof(PrDrawStreamTileCell));
            drawGpuSegmentPlace(s, base, push.parts);
            prGpuCommandsSetPush(work, &push, sizeof(push));
            prGpuPassDraw(p, 4, t.cells, 0, 0);
            prGpuPassEnd(p);
            prGpuCommandsTextureBarrier(work, t.texture, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
                PrGpuAccessFlag_ShaderRead);
        }
    }
    prGpuCommandsEndDeviceWork(work);
    return true;
}

// Takes a reference to the segment of each of the plan's runs, deriving those that no frame has, whose records each
// frame that draws them streams (placeSegments), and stores in a buffer of segments the records of those that a frame
// drew before, which frames after it are likely to draw again. Returns Limit if the device has no memory for them, and
// then keeps no record and takes no reference; the frame's references so far stay.
PrStatus takeKeys(DrawGpuExecutor* x, DrawGpuFrame* f, const PrDrawPlan* plan) {
    bool fresh = (x->reference & PrDrawGpuReferenceFlag_NoCache) != 0;
    RawArray<uint64_t> derived;
    RawArray<uint64_t> kept;
    bool ramped = true;
    const uint32_t firstKey = f->segments.count;
    for (uint32_t i = 0; i < plan->passCount; ++i) {
        const PrDrawPlanPass& p = plan->passes[i];
        if (p.kind != PrDrawPassKind_Draw)
            continue;
        uint32_t at = segmentIndex(x, p.id);
        if (at != kArrayMissing && x->segments.data[at].listed == x->prepares)
            continue;
        if (at != kArrayMissing && fresh && x->segments.data[at].references == 0)
            at = kArrayMissing;
        if (at == kArrayMissing) {
            DrawGpuSegment made{.store = kArrayMissing};
            if (!drawGpuSegmentFromStream(x->encoder, *plan, p, made))
                ramped = false;
            PR_ASSERT(drawGpuSegmentValid(made, made.held.data, plan->pageCount));
            x->segmentIds.insert(p.id, x->segments.count);
            x->segments.push(made);
            at = x->segments.count - 1;
            derived.push(p.id);
        } else if (x->segments.data[at].store == kArrayMissing) {
            kept.push(p.id);
        }
        x->segments.data[at].listed = x->prepares;
        ++x->segments.data[at].references;
        f->segments.push(DrawGpuSegmentKey{.id = p.id});
    }
    RawArray<uint32_t> made;
    for (uint64_t id : derived)
        made.push(segmentIndex(x, id));
    derived.reset();
    RawArray<uint32_t> storing;
    for (uint64_t id : kept)
        storing.push(segmentIndex(x, id));
    kept.reset();
    bool stored = ramped && renderTiles(x, made) && storeRecords(x, storing);
    made.reset();
    storing.reset();
    if (stored)
        return PrStatus_Ok;
    RawArray<DrawGpuSegmentKey> taken;
    taken.append(f->segments.data + firstKey, f->segments.count - firstKey);
    f->segments.count = firstKey;
    releaseKeys(x, taken);
    taken.reset();
    return PrStatus_Limit;
}

// Takes references to the segments that the plan runs, deriving those that no frame has, and keeps the references of
// the frame's last plan until the prepare ends (releasePrevious). Returns Limit if the device has no memory for the
// records of those that it derived, which it then keeps none of.
PrStatus takeSegments(DrawGpuExecutor* x, DrawGpuFrame* f, const PrDrawPlan* plan) {
    releaseKeys(x, f->previous);
    RawArray<DrawGpuSegmentKey> previous = f->segments;
    f->segments = f->previous;
    f->previous = previous;
    x->encodedBytes = 0;
    PrStatus status = takeKeys(x, f, plan);
    if (status != PrStatus_Ok)
        releaseSegments(x, f);
    return status;
}

// Drops the references of the frame's last plan, once its prepare has taken its own.
void releasePrevious(DrawGpuExecutor* x, DrawGpuFrame* f) {
    releaseKeys(x, f->previous);
}

// Makes the textures of the plan's atlas pages, uploads what changed, and frees the pages that it no longer has. The
// atlas belongs to the renderer, so each plan's changes are uploaded in the order that plans were planned. A pixel
// reads a page only at its entries' texels, and every entry of a page that the executor has not seen was rasterized by
// the plan that first names it, so a new page uploads that plan's changes alone. Returns Limit if a page has no
// texture.
PrStatus syncPages(DrawGpuExecutor* x, DrawGpuFrame* f, const PrDrawPlan* plan) {
    for (DrawGpuPage& p : x->pages)
        p.seen = false;
    // The blank texture first, which a program reads where an instance has no page, then each page.
    f->pages.clear();
    f->pages.push(DrawGpuPageView{.texture = x->blank.id, .extent = PrUVec2{1, 1}});
    PrStatus status = PrStatus_Ok;
    for (uint32_t i = 0; i < plan->pageCount; ++i) {
        const PrDrawPlanPage& page = plan->pages[i];
        uint32_t at = kArrayMissing;
        for (uint32_t k = 0; k < x->pages.count && at == kArrayMissing; ++k)
            at = x->pages.data[k].id == page.id ? k : kArrayMissing;
        PrIRect changed = page.changed;
        // A plan prepared again holds the changes that its first prepare uploaded.
        if (plan->id == f->planId)
            changed = PrIRect{};
        if (at == kArrayMissing || x->pages.data[at].extent.x != page.texels.extent.x ||
                x->pages.data[at].extent.y != page.texels.extent.y) {
            // A page whose extent changed is uploaded whole.
            if (at != kArrayMissing) {
                prGpuTextureRelease(x->base.device, x->pages.data[at].texture);
                changed = PrIRect{0, 0, int32_t(page.texels.extent.x), int32_t(page.texels.extent.y)};
            } else {
                at = x->pages.count;
                x->pages.push(DrawGpuPage{.id = page.id});
                changed = page.changed;
            }
            // The programs read a page's coverage in its red.
            PrGpuTextureDesc desc =
                prGpuTextureDesc2d(PrGpuFormat_R8, page.texels.extent, PrGpuTextureUsageFlag_Sampled);
            desc.name = "draw atlas page";
            PrGpuTexture texture{};
            // A page without a texture makes one again, and uploads itself whole, at the next prepare.
            bool made = prGpuTextureCreate(x->base.device, &desc, &texture) == PrStatus_Ok;
            if (!made)
                status = PrStatus_Limit;
            x->pages.data[at].texture = texture;
            x->pages.data[at].extent = made ? page.texels.extent : PrUVec2{0, 0};
        }
        DrawGpuPage& p = x->pages.data[at];
        p.seen = true;
        changed = prIRectIntersect(changed, PrIRect{0, 0, int32_t(p.extent.x), int32_t(p.extent.y)});
        if (!prIRectIsEmpty(changed) && p.texture.id != 0) {
            PrPixelView region{
                page.texels.data + size_t(changed.top) * page.texels.stride + size_t(changed.left),
                page.texels.stride,
                boxExtent(changed),
            };
            prGpuTextureWrite(x->base.device, p.texture, PrIVec2{changed.left, changed.top}, region);
            f->stats.uploadBytes += uint64_t(region.extent.x) * region.extent.y;
        }
        f->pages.push(DrawGpuPageView{.texture = p.texture.id, .extent = p.extent});
    }
    for (uint32_t k = x->pages.count; k-- > 0;) {
        if (!x->pages.data[k].seen) {
            prGpuTextureRelease(x->base.device, x->pages.data[k].texture);
            x->pages.data[k] = x->pages.last();
            x->pages.pop();
        }
    }
    return status;
}

// ---------------------------------------------------------------------------------------------------------------------
// Scheduling and surfaces

// The surfaces that a pass reads: the plan's list, its snapshot's and a copy's source.
template <typename Fn>
void eachRead(const PrDrawPlan* plan, const PrDrawPlanPass& p, Fn fn) {
    for (uint32_t k = 0; k < p.readCount; ++k)
        fn(plan->reads[p.firstRead + k]);
    if (p.kind == PrDrawPassKind_Copy)
        fn(p.from);
    if (p.snapshot != 0 && plan->views[p.snapshot - 1].surface != 0)
        fn(plan->views[p.snapshot - 1].surface - 1);
}

// Decides the order of the plan's prepare passes and which surfaces share textures, as the file's comment says.
void schedule(DrawGpuExecutor* x, DrawGpuFrame* f, const PrDrawPlan* plan) {
    const uint32_t n = plan->passCount;
    f->order.clear();
    f->packs.clear();
    RawArray<DrawGpuPlace> places;
    places.resizeZeroed(n);
    bool share = (x->reference & PrDrawGpuReferenceFlag_OwnTextures) == 0;
    // Which passes move: a pass alone in drawing a transient surface, clearing it first, after every pass that draws
    // what it reads. Its surface shares a texture if it is small and read only at its pixels. A pass whose surface does
    // not share moves only to follow a moved pass that it reads, since moving it later only keeps its surface longer.
    for (uint32_t i = 0; i < n && share; ++i) {
        const PrDrawPlanPass& p = plan->passes[i];
        DrawGpuPlace& place = places.data[i];
        place.until = n;
        const PrDrawPlanSurface& s = plan->surfaces[p.surface];
        const DrawGpuSurface& g = f->surfaces.data[p.surface];
        bool clears = p.kind == PrDrawPassKind_Step || (p.flags & PrDrawPassFlag_Clear) != 0;
        if (p.kind == PrDrawPassKind_Copy || !clears || (p.flags & (PrDrawPassFlag_Beneath | PrDrawPassFlag_Render)) != 0 ||
                p.snapshot != 0 || s.kind != PrDrawSurfaceKind_Transient || g.writers != 1 ||
                (s.flags & PrDrawSurfaceFlag_Mipmapped) != 0)
            continue;
        bool complete = true;
        bool follows = false;
        uint32_t level = 0;
        eachRead(plan, p, [&](uint32_t read) {
            const DrawGpuSurface& r = f->surfaces.data[read];
            complete = complete && read != p.surface && r.lastDraw <= i;
            if (r.lastDraw != 0 && places.data[r.lastDraw - 1].moves) {
                uint32_t below = places.data[r.lastDraw - 1].level + 1;
                level = below > level ? below : level;
                follows = true;
            }
        });
        if (!complete)
            continue;
        PrUVec2 extent = boxExtent(s.box);
        uint32_t most = kPackSize - 2 * uint32_t(kGutter);
        place.shares = !g.sampled && (s.flags & PrDrawSurfaceFlag_Exact) == 0 && extent.x != 0 &&
            uint64_t(extent.x) * extent.y <= kPackMaxTexels && extent.x <= most && extent.y <= most;
        place.moves = place.shares || follows;
        place.level = level;
    }
    // A moved pass runs before the first pass that reads its surface and stays in place, and before any moved reader.
    for (uint32_t i = n; i-- > 0 && share;) {
        const PrDrawPlanPass& p = plan->passes[i];
        uint32_t until = places.data[i].moves ? places.data[i].until : i;
        eachRead(plan, p, [&](uint32_t read) {
            const DrawGpuSurface& r = f->surfaces.data[read];
            if (r.lastDraw == 0 || r.lastDraw - 1 >= i)
                return;
            DrawGpuPlace& writer = places.data[r.lastDraw - 1];
            if (writer.moves && until < writer.until)
                writer.until = until;
        });
    }
    RawArray<uint32_t> moved;
    for (uint32_t i = 0; i < n; ++i) {
        if (places.data[i].moves)
            moved.push(i);
    }
    auto formatOf = [&](uint32_t i) { return f->surfaces.data[plan->passes[i].surface].format; };
    sortItems(moved.span(), [&](uint32_t a, uint32_t b) {
        const DrawGpuPlace& pa = places.data[a];
        const DrawGpuPlace& pb = places.data[b];
        if (pa.until != pb.until)
            return pa.until < pb.until;
        if (pa.level != pb.level)
            return pa.level < pb.level;
        if (formatOf(a) != formatOf(b))
            return formatOf(a) < formatOf(b);
        if (pa.shares != pb.shares)
            return pa.shares;
        return a < b;
    });
    uint32_t next = 0;
    auto emitMoved = [&](uint32_t before) {
        while (next < moved.count && places.data[moved.data[next]].until == before) {
            uint32_t end = next + 1;
            const DrawGpuPlace& first = places.data[moved.data[next]];
            while (end < moved.count && places.data[moved.data[end]].until == first.until &&
                    places.data[moved.data[end]].level == first.level &&
                    formatOf(moved.data[end]) == formatOf(moved.data[next]) &&
                    places.data[moved.data[end]].shares == first.shares)
                ++end;
            if (!first.shares || end - next < 2) {
                for (uint32_t m = next; m < end; ++m)
                    f->order.push(moved.data[m]);
                next = end;
                continue;
            }
            sortItems(Span<uint32_t>{moved.data + next, end - next}, [&](uint32_t a, uint32_t b) {
                PrIRect ba = plan->surfaces[plan->passes[a].surface].box;
                PrIRect bb = plan->surfaces[plan->passes[b].surface].box;
                if (prIRectHeight(ba) != prIRectHeight(bb))
                    return prIRectHeight(ba) > prIRectHeight(bb);
                return a < b;
            });
            for (uint32_t at = next; at < end;) {
                prRectPackClear(x->packer);
                uint32_t pack = f->packs.count + 1;
                PrUVec2 extent{0, 0};
                uint32_t packed = at;
                for (; packed < end; ++packed) {
                    uint32_t surface = plan->passes[moved.data[packed]].surface;
                    PrIRect box{};
                    if (!prRectPackPlace(x->packer, boxExtent(plan->surfaces[surface].box), &box))
                        break;
                    DrawGpuSurface& g = f->surfaces.data[surface];
                    g.pack = pack;
                    g.at = PrIVec2{box.left, box.top};
                    uint32_t right = uint32_t(box.right + kGutter);
                    uint32_t bottom = uint32_t(box.bottom + kGutter);
                    extent.x = right > extent.x ? right : extent.x;
                    extent.y = bottom > extent.y ? bottom : extent.y;
                    f->order.push(moved.data[packed]);
                }
                PR_ASSERT(packed > at && "a packed surface fits an empty texture");
                f->packs.push(DrawGpuPack{.extent = extent, .format = formatOf(moved.data[at])});
                at = packed;
            }
            next = end;
        }
    };
    for (uint32_t i = 0; i < n; ++i) {
        if (places.data[i].moves)
            continue;
        if (share)
            emitMoved(i);
        if ((plan->passes[i].flags & PrDrawPassFlag_Render) == 0)
            f->order.push(i);
    }
    if (share)
        emitMoved(n);
    places.reset();
    moved.reset();
}

// Gives each surface its texture, for the passes in the frame's order.
void assignTextures(DrawGpuExecutor* x, DrawGpuFrame* f, const PrDrawPlan* plan, const PrDrawTarget* target) {
    // Each surface's first and last position in the order; the Render passes come after every other.
    for (DrawGpuSurface& g : f->surfaces) {
        g.first = kRenderPosition;
        g.last = 0;
    }
    auto use = [&](uint32_t surface, uint32_t position, bool draws) {
        DrawGpuSurface& g = f->surfaces.data[surface];
        if (draws && position < g.first)
            g.first = position;
        if (position > g.last || position == kRenderPosition)
            g.last = position;
    };
    RawArray<uint32_t> positions;
    positions.resize(plan->passCount);
    for (uint32_t i = 0; i < plan->passCount; ++i)
        positions.data[i] = kRenderPosition;
    for (uint32_t k = 0; k < f->order.count; ++k)
        positions.data[f->order.data[k]] = k;
    for (uint32_t i = 0; i < plan->passCount; ++i) {
        const PrDrawPlanPass& p = plan->passes[i];
        uint32_t position = positions.data[i];
        use(p.surface, position, true);
        eachRead(plan, p, [&](uint32_t read) { use(read, position, false); });
    }
    positions.reset();
    for (DrawGpuPack& pack : f->packs) {
        pack.first = kRenderPosition;
        pack.last = 0;
    }
    for (const DrawGpuSurface& g : f->surfaces) {
        if (g.pack == 0)
            continue;
        DrawGpuPack& pack = f->packs.data[g.pack - 1];
        pack.first = g.first < pack.first ? g.first : pack.first;
        pack.last = g.last > pack.last ? g.last : pack.last;
    }
    for (DrawGpuPack& pack : f->packs) {
        pack.pooled = takePooled(x, f, pack.extent, pack.format, false, false, pack.first, pack.last);
        if (pack.pooled == kArrayMissing)
            f->status = PrStatus_Limit;
    }
    // Surfaces in the order of their first use, so that a texture passes to a later surface once its last reader ran.
    RawArray<uint32_t> byFirst;
    for (uint32_t i = 0; i < plan->surfaceCount; ++i)
        byFirst.push(i);
    sortItems(byFirst.span(), [&](uint32_t a, uint32_t b) {
        return f->surfaces.data[a].first < f->surfaces.data[b].first || (f->surfaces.data[a].first ==
            f->surfaces.data[b].first && a < b);
    });
    for (uint32_t i : byFirst) {
        const PrDrawPlanSurface& s = plan->surfaces[i];
        DrawGpuSurface& g = f->surfaces.data[i];
        bool mipmapped = (s.flags & PrDrawSurfaceFlag_Mipmapped) != 0;
        switch (s.kind) {
            case PrDrawSurfaceKind_Target: break;
            case PrDrawSurfaceKind_Beneath: {
                const PrDrawBeneath* beneath = target->beneath;
                if (beneath != nullptr && beneath->kind == PrDrawBeneathKind_Texture) {
                    g.texture = beneath->texture;
                    g.at = PrIVec2{s.box.left + beneath->origin.x, s.box.top + beneath->origin.y};
                    g.size = prGpuTextureExtent(x->base.device, beneath->texture);
                }
                break;
            }
            case PrDrawSurfaceKind_Kept: {
                bool exact = g.sampled || (s.flags & PrDrawSurfaceFlag_Exact) != 0;
                DrawGpuKeyed k = keyedTexture(x, f->kept, s, g.format, exact, g.gathered);
                if (k.texture.id == 0 && (s.flags & PrDrawSurfaceFlag_Drawn) != 0)
                    f->status = PrStatus_Limit;
                g.texture = k.texture;
                g.size = k.extent;
                g.gutter = k.gutter;
                g.at = k.gutter ? PrIVec2{kGutter, kGutter} : PrIVec2{0, 0};
                break;
            }
            default: {
                if ((s.flags & PrDrawSurfaceFlag_Drawn) == 0 && g.first == kRenderPosition)
                    break;
                if (g.pack != 0) {
                    const DrawGpuPack& pack = f->packs.data[g.pack - 1];
                    if (pack.pooled != kArrayMissing) {
                        g.texture = x->pool.data[pack.pooled].texture;
                        g.size = x->pool.data[pack.pooled].extent;
                        g.gutter = true;
                    }
                    break;
                }
                bool exact = g.sampled || (s.flags & PrDrawSurfaceFlag_Exact) != 0;
                g.gutter = g.gathered && !exact && !mipmapped && !g.hostDrawn;
                PrUVec2 extent = boxExtent(s.box);
                if (g.gutter) {
                    extent = withGutter(extent);
                    g.at = PrIVec2{kGutter, kGutter};
                }
                uint32_t pooled = takePooled(x, f, extent, g.format, exact, mipmapped, g.first, g.last);
                if (pooled == kArrayMissing) {
                    f->status = PrStatus_Limit;
                } else {
                    g.texture = x->pool.data[pooled].texture;
                    g.size = x->pool.data[pooled].extent;
                }
                break;
            }
        }
    }
    byFirst.reset();
}

// ---------------------------------------------------------------------------------------------------------------------
// Encoding

// What the texture slots of a draw hold, on a device of slots.
struct DrawGpuBindings {
    PrGpuTexture textures[DrawGpuSlot_Count];
    PrGpuSampler samplers[DrawGpuSlot_Count];
};

// Binds a texture and a sampler to a slot. No texture keeps what the slot holds, sampler and all, or binds the blank
// texture to a slot that holds none.
void bindSlot(DrawGpuExecutor* x, PrGpuCommands* commands, DrawGpuBindings& b, uint32_t slot, PrGpuTexture texture,
        uint32_t sampler) {
    if (texture.id == 0) {
        if (b.textures[slot].id != 0)
            return;
        texture = x->blank;
    }
    PrGpuSampler s{x->samplers[sampler]};
    if (b.textures[slot].id == texture.id && b.samplers[slot].id == s.id)
        return;
    prGpuCommandsSetTexture(commands, slot, texture, s);
    b.textures[slot] = texture;
    b.samplers[slot] = s;
}

// Binds a view's texture and the texture of the view under it to a pair of slots.
void bindView(DrawGpuExecutor* x, DrawGpuFrame* f, PrGpuCommands* commands, DrawGpuBindings& b, uint32_t slot, uint32_t view,
        uint32_t sampler) {
    if (view == 0)
        return;
    const DrawGpuView& v = f->views.data[view - 1];
    bindSlot(x, commands, b, slot, PrGpuTexture{v.texture}, sampler);
    uint32_t under = v.under != 0 ? f->views.data[v.under - 1].texture : v.texture;
    bindSlot(x, commands, b, slot + 1, PrGpuTexture{under}, 0);
}

void bindFrame(DrawGpuExecutor* x, DrawGpuFrame* f, PrGpuCommands* commands) {
    prGpuCommandsSetUniforms(commands, &f->uniforms, sizeof(f->uniforms));
    if (x->slots) {
        prGpuCommandsSetBuffer(commands, 0, f->data, f->dataOffset);
        // Before any segment paints a ramp, the slot of ramps holds the frame's data, which nothing reads there.
        PrGpuBuffer ramps = x->encoder.ramps.buffer;
        prGpuCommandsSetBuffer(commands, 2, ramps.id != 0 ? ramps : f->data, ramps.id != 0 ? 0 : f->dataOffset);
    }
}

// The pass's surface as the attachment holds it.
struct DrawGpuInto {
    PrIRect box;                    // the surface's pixels that the pass draws
    PrIVec2 at;                     // the attachment's texel of the box's top left
    PrIRect scissor;
    PrGpuFormat format;
    bool single;
};

// Sets the pass's viewport and scissor to the surface's box, and returns the push data that places draws in it.
DrawGpuPush beginInto(PrGpuPass* pass, const DrawGpuInto& into) {
    float width = float(prIRectWidth(into.box));
    float height = float(prIRectHeight(into.box));
    prGpuPassSetViewport(pass, PrRect{
        float(into.at.x), float(into.at.y), float(into.at.x) + width,
        float(into.at.y) + height,
    }, 0, 1);
    prGpuPassSetScissor(pass, into.scissor);
    DrawGpuPush push{};
    push.into = PrDrawStreamFloat4{{float(into.box.left), float(into.box.top), width, height}};
    push.origin = PrVec2{float(into.box.left - into.at.x), float(into.box.top - into.at.y)};
    push.flags = into.single ? DrawGpuPassFlag_Single : 0;
    return push;
}

// The pipeline of a draw, in a pass that reads the destination from a snapshot or not.
DrawGpuPipe drawPipe(const DrawGpuDraw& d, bool snapshot) {
    switch (d.mode) {
        case PrDrawStreamMode_Read:
            return programPipe(d.program, d.variant, snapshot ? DrawGpuEpilogue_Snapshot : DrawGpuEpilogue_Read);
        case PrDrawStreamMode_Add: return programPipe(d.program, d.variant, DrawGpuEpilogue_Add);
        case PrDrawStreamMode_Opaque:
        case PrDrawStreamMode_Write: return programPipe(d.program, d.variant, DrawGpuEpilogue_Replace);
        default: return programPipe(d.program, d.variant, DrawGpuEpilogue_Over);
    }
}

// The textures that a run of a draw pass's segment reads, as a device of slots binds them.
DrawGpuBound boundOf(const DrawGpuFrame* f, const PrDrawPlan* plan, const PrDrawPlanPass& p, const DrawGpuSegment& s,
        const PrDrawStreamKeys& k) {
    auto view = [&](uint32_t slot) { return (plan->slots[p.firstSlot + slot - 1] + 1) | kBoundView; };
    DrawGpuBound b{};
    if ((k.paint & kPrDrawStreamKeySlot) != 0)
        b.paint = view(k.paint & ~(kPrDrawStreamKeySlot | kPrDrawStreamKeySingle));
    else if (k.paint != 0)
        b.paint = s.images.data[k.paint - 1].id;
    b.sampler = k.sampler;
    // A cover's texture: a cell's texture, an atlas page or a view.
    for (uint32_t i = 0; i < kPrDrawStreamCovers; ++i) {
        const uint32_t key = k.covers[i];
        if ((key & kPrDrawStreamKeyImage) != 0)
            b.covers[i] = s.images.data[(key & ~kPrDrawStreamKeyImage) - 1].id;
        else if ((key & kPrDrawStreamKeyPage) != 0)
            b.covers[i] = f->pages.data[key & ~kPrDrawStreamKeyPage].texture;
        else if (key != 0)
            b.covers[i] = view(key);
    }
    return b;
}

// Lists each drawing pass's draws (DrawGpuDraw), one for each run of its segment in order, as the stream joined its
// instances into runs, and the placements that they read: one for each pass that draws.
void gatherDraws(DrawGpuExecutor* x, DrawGpuFrame* f, const PrDrawPlan* plan) {
    // A plan prepared again draws as it did, unless its segments moved, or on a device of slots, where a draw's
    // textures follow the frame's.
    if (!x->slots && plan->id == f->gatheredPlan && x->stored == f->gatheredStored)
        return;
    f->gatheredPlan = x->slots ? 0 : plan->id;
    f->gatheredStored = x->stored;
    f->placements.clear();
    f->placementIds.clear();
    f->draws.clear();
    f->passDraws.clear();
    for (uint32_t i = 0; i < plan->passCount; ++i) {
        const PrDrawPlanPass& p = plan->passes[i];
        f->passDraws.push(f->draws.count);
        if (p.kind != PrDrawPassKind_Draw)
            continue;
        const uint32_t at = segmentIndex(x, p.id);
        if (at == kArrayMissing)
            continue;
        const DrawGpuSegment& s = x->segments.data[at];
        PrIRect surface = plan->surfaces[p.surface].box;
        if ((p.flags & PrDrawPassFlag_Render) != 0)
            surface = PrIRect{0, 0, int32_t(plan->extent.x), int32_t(plan->extent.y)};
        const PrIRect box = prIRectIntersect(p.box, surface);
        if (prIRectIsEmpty(box) || s.runs.count == 0)
            continue;
        const uint32_t placement = f->placements.count;
        f->placements.push(DrawGpuPlacement{.box = box, .slots = p.firstSlot});
        f->placementIds.push(p.id);
        for (const DrawGpuRun& g : s.runs) {
            // A run of an image that holds nothing draws nothing.
            if (g.keys.paint != 0 && (g.keys.paint & kPrDrawStreamKeySlot) == 0 && s.images.data[g.keys.paint - 1].id == 0)
                continue;
            f->draws.push(DrawGpuDraw{
                .mode = g.mode,
                .program = g.program,
                .variant = g.variant,
                .bound = x->slots ? boundOf(f, plan, p, s, g.keys) : DrawGpuBound{},
                .placement = placement,
                .first = g.first,
                .count = g.count,
                .pixels = g.pixels,
            });
        }
    }
    f->passDraws.push(f->draws.count);
}

// Draws the pass's draws into `pass`.
void encodeDraws(DrawGpuExecutor* x, DrawGpuFrame* f, const PrDrawPlan* plan, uint32_t index, PrGpuPass* pass,
        const DrawGpuInto& into) {
    const PrDrawPlanPass& p = plan->passes[index];
    PrGpuCommands* commands = prGpuPassCommands(pass);
    DrawGpuPush push = beginInto(pass, into);
    push.snapshot = p.snapshot;
    DrawGpuBindings bindings{};
    if (p.snapshot != 0)
        prGpuCommandsSetTexture(commands, DrawGpuSlot_Snapshot, PrGpuTexture{
            f->views.data[p.snapshot - 1].texture != 0 ? f->views.data[p.snapshot - 1].texture : x->blank.id,
        }, PrGpuSampler{});
    else if (x->slots)
        prGpuCommandsSetTexture(commands, DrawGpuSlot_Snapshot, x->blank, PrGpuSampler{x->samplers[0]});
    PrGpuPipeline bound{};
    uint32_t boundSegment = 0;
    PrIRect scissor = into.scissor;
    DrawGpuFormatPipes& pipes = formatPipes(x, into.format);
    for (uint32_t k = f->passDraws.data[index]; k < f->passDraws.data[index + 1]; ++k) {
        const DrawGpuDraw& d = f->draws.data[k];
        // A draw of a program whose pipeline compiles still draws by the generic program's.
        DrawGpuPipe pipe = drawPipe(d, p.snapshot != 0);
        if (essentialPipe(pipe) != pipe && (x->genericOnly || pipeState(x, pipes, pipe) != PrGpuPipelineState_Ready))
            pipe = essentialPipe(pipe);
        PrGpuPipeline pipeline = readyPipeline(x, f, pipes, pipe);
        if (pipeline.id == 0 || d.count == 0)
            continue;
        if (pipeline.id != bound.id) {
            prGpuCommandsSetPipeline(commands, pipeline);
            bound = pipeline;
        }
        if (x->slots) {
            const uint32_t segment = f->placements.data[d.placement].segment;
            if (segment != boundSegment) {
                prGpuCommandsSetBuffer(commands, 1, PrGpuBuffer{segment}, 0);
                boundSegment = segment;
            }
            const DrawGpuBound& b = d.bound;
            // A view's texture alone: no draw reads the view under it.
            auto bindPair = [&](uint32_t slot, uint32_t key, uint32_t sampler) {
                if ((key & kBoundView) != 0)
                    key = f->views.data[(key & ~kBoundView) - 1].texture;
                if (key != 0)
                    bindSlot(x, commands, bindings, slot, PrGpuTexture{key}, sampler);
            };
            // Pages and masks are read at their texels' centers by the nearest sampler that clamps.
            constexpr uint32_t kTexelSampler = kPrDrawStreamNearestSamplers +
                PrDrawStreamAddress_Clamp * PrDrawStreamAddress_Count + PrDrawStreamAddress_Clamp;
            uint32_t sampler = b.sampler != 0 ? b.sampler - 1 : 0;
            bindPair(DrawGpuSlot_Paint, b.paint, sampler);
            bindPair(DrawGpuSlot_Coverage, b.covers[0], kTexelSampler);
            bindPair(DrawGpuSlot_Clip, b.covers[1], kTexelSampler);
            bindPair(DrawGpuSlot_Mask, b.covers[2], kTexelSampler);
            for (uint32_t slot = DrawGpuSlot_Coverage; slot < DrawGpuSlot_Count; ++slot)
                bindSlot(x, commands, bindings, slot, PrGpuTexture{}, 0);
        }
        PrDrawPipelineStats& stats = f->stats.pipelines[statOf(pipe)];
        stats.primitives += d.count;
        stats.pixels += d.pixels;
        // A draw is cut to its placement's box by the scissor.
        push.placement = d.placement;
        push.first = d.first;
        push.form = d.program;
        const PrIVec2 to{into.at.x - into.box.left, into.at.y - into.box.top};
        const PrIRect wanted = prIRectIntersect(into.scissor, prIRectOffset(f->placements.data[d.placement].box, to));
        if (prIRectIsEmpty(wanted))
            continue;
        if (!prIRectEquals(wanted, scissor)) {
            prGpuPassSetScissor(pass, wanted);
            scissor = wanted;
        }
        prGpuCommandsSetPush(commands, &push, sizeof(push));
        prGpuPassDraw(pass, 4, d.count, 0, 0);
        ++stats.draws;
        ++f->stats.deviceDraws;
        f->stats.primitives += d.count;
    }
    if (!prIRectEquals(scissor, into.scissor))
        prGpuPassSetScissor(pass, into.scissor);
}

// The kind of head of a pass whose first step is of the operation (draw_gpu_programs.slang's steps).
DrawGpuStepHead stepHeadOf(PrDrawStepOp op) {
    switch (op) {
        case PrDrawStepOp_BlurX:
        case PrDrawStepOp_BlurY: return DrawGpuStepHead_Blur;
        case PrDrawStepOp_Reduce: return DrawGpuStepHead_Reduce;
        case PrDrawStepOp_Expand: return DrawGpuStepHead_Expand;
        case PrDrawStepOp_Offset:
        case PrDrawStepOp_Shadow: return DrawGpuStepHead_Offset;
        case PrDrawStepOp_MorphologyX:
        case PrDrawStepOp_MorphologyY: return DrawGpuStepHead_Morphology;
        case PrDrawStepOp_Convolution: return DrawGpuStepHead_Convolution;
        case PrDrawStepOp_Turbulence: return DrawGpuStepHead_Turbulence;
        case PrDrawStepOp_Pad: return DrawGpuStepHead_Pad;
        case PrDrawStepOp_Displacement: return DrawGpuStepHead_Displacement;
        case PrDrawStepOp_Lighting: return DrawGpuStepHead_Lighting;
        default: return DrawGpuStepHead_None;
    }
}

// Returns the input that a step of the operation reads at other pixels than its own when it heads its pass, or 3 for
// none.
uint32_t gatheredInput(uint32_t op) {
    switch (op) {
        case PrDrawStepOp_Turbulence: return 3;
        case PrDrawStepOp_Shadow: return 1;
        default: return stepHeadOf(PrDrawStepOp(op)) != DrawGpuStepHead_None ? 0 : 3;
    }
}

// Writes the views that a pass of steps reads to the pairs of texture slots that hold them: the view that its head
// gathers in the pair of that input's place, and each other view once, in the pair of the place of the first input that
// reads it where that is free, so that a pass of one step binds each input's view at its own place. Returns the pairs
// used.
uint32_t passViews(const DrawGpuFrame* f, const PrDrawPlanPass& p, uint32_t views[kPrDrawPassMaxViews]) {
    for (uint32_t k = 0; k < uint32_t(kPrDrawPassMaxViews); ++k)
        views[k] = 0;
    // A head reads the input that it gathers from the pair of its own place.
    const DrawGpuStep& first = f->steps.data[p.step];
    uint32_t which = gatheredInput(first.op);
    if (which <= 2 && first.inputs[which] < uint32_t(kPrDrawStepInputEarlier))
        views[which] = first.inputs[which];
    for (uint32_t s = p.step; s < p.step + p.stepCount; ++s) {
        const DrawGpuStep& step = f->steps.data[s];
        for (uint32_t k = 0; k < 3; ++k) {
            uint32_t input = step.inputs[k];
            if (input == 0 || input >= uint32_t(kPrDrawStepInputEarlier))
                continue;
            bool placed = false;
            for (uint32_t j = 0; j < uint32_t(kPrDrawPassMaxViews) && !placed; ++j)
                placed = views[j] == input;
            uint32_t at = views[k] == 0 ? k : 0;
            while (!placed && at < uint32_t(kPrDrawPassMaxViews) && views[at] != 0)
                ++at;
            if (!placed && at < uint32_t(kPrDrawPassMaxViews))
                views[at] = input;
        }
    }
    uint32_t used = uint32_t(kPrDrawPassMaxViews);
    while (used > 0 && views[used - 1] == 0)
        --used;
    return used;
}

// The pipeline of a pass of steps: the step program specialized by its head (pr/draw_plan.h).
DrawGpuPipe passPipe(const DrawGpuFrame* f, const PrDrawPlanPass& p) {
    return stepPipe(stepHeadOf(PrDrawStepOp(f->steps.data[p.step].op)));
}

// Adds `pipe` to the pipelines that the plan draws with into attachments of `format`.
void needPipe(RawArray<DrawGpuNeeds>& needs, PrGpuFormat format, DrawGpuPipe pipe) {
    DrawGpuNeeds* n = nullptr;
    for (DrawGpuNeeds& k : needs) {
        if (k.format == format)
            n = &k;
    }
    if (n == nullptr) {
        needs.push(DrawGpuNeeds{.format = format});
        n = &needs.last();
    }
    for (DrawGpuPipe p : n->pipes) {
        if (p == pipe)
            return;
    }
    n->pipes.push(pipe);
}

// Asks for each pipeline of a list that has not been asked for.
void askList(DrawGpuExecutor* x, const RawArray<DrawGpuNeeds>& list) {
    for (const DrawGpuNeeds& n : list) {
        DrawGpuFormatPipes& pipes = formatPipes(x, n.format);
        for (DrawGpuPipe pipe : n.pipes)
            askPipeline(x, pipes, pipe);
    }
}

// Finds the pipelines that the plan's passes draw with, the Render passes into the target's format: those that it
// cannot draw without, the generic program's among them, which it asks for at once, so that they compile together and a
// frame waits for the slowest rather than for each in turn; and those of the programs that the generic program stands
// in for until they compile, which it never waits for, and asks for once the others can draw (pipelinesDraw), so that
// they do not compete with them.
void askPipelines(DrawGpuExecutor* x, DrawGpuFrame* f, const PrDrawPlan* plan) {
    RawArray<DrawGpuNeeds>* const lists[] = {&f->needs, &f->asks};
    for (RawArray<DrawGpuNeeds>* list : lists) {
        for (DrawGpuNeeds& n : *list)
            n.pipes.reset();
        list->clear();
    }
    for (uint32_t i = 0; i < plan->passCount; ++i) {
        const PrDrawPlanPass& p = plan->passes[i];
        if (p.kind == PrDrawPassKind_Copy)
            continue;
        bool render = (p.flags & PrDrawPassFlag_Render) != 0;
        PrGpuFormat format = render ? targetFormat(plan->format) : f->surfaces.data[p.surface].format;
        if (p.kind == PrDrawPassKind_Step) {
            if (p.stepCount != 0 && p.stepCount <= uint32_t(kPrDrawPassMaxSteps))
                needPipe(f->needs, format, passPipe(f, p));
            continue;
        }
        for (uint32_t k = f->passDraws.data[i]; k < f->passDraws.data[i + 1]; ++k) {
            const DrawGpuPipe pipe = drawPipe(f->draws.data[k], p.snapshot != 0);
            needPipe(f->needs, format, essentialPipe(pipe));
            if (!x->genericOnly && essentialPipe(pipe) != pipe)
                needPipe(f->asks, format, pipe);
        }
    }
    for (const DrawGpuPrePass& pre : f->prePasses) {
        PrDrawPlanPass one{};
        one.step = pre.step;
        one.stepCount = 1;
        needPipe(f->needs, pre.format, passPipe(f, one));
    }
    askList(x, f->needs);
}

// Returns Ok once every pipeline that the frame's plan cannot draw without can draw (pipeDraws), waiting for those that
// cannot where the frame waits and the device can; otherwise Pending while one compiles, or NotSupported if one failed.
// It never waits for the pipelines of the programs that the generic program stands in for (essentialPipe), which it
// asks for once the others can draw.
PrStatus pipelinesDraw(DrawGpuExecutor* x, DrawGpuFrame* f) {
    bool wait = f->base.waits && x->pipelineWait;
    PrStatus status = PrStatus_Ok;
    for (const DrawGpuNeeds& n : f->needs) {
        DrawGpuFormatPipes& pipes = formatPipes(x, n.format);
        for (DrawGpuPipe pipe : n.pipes) {
            PrStatus draws = pipeDraws(x, pipes, pipe, wait);
            if (draws == PrStatus_Pending)
                return PrStatus_Pending;
            status = status != PrStatus_Ok ? status : draws;
        }
    }
    if (status == PrStatus_Ok)
        askList(x, f->asks);
    return status;
}

void encodeStep(DrawGpuExecutor* x, DrawGpuFrame* f, const PrDrawPlanPass& p, PrGpuPass* pass, const DrawGpuInto& into) {
    PrGpuCommands* commands = prGpuPassCommands(pass);
    if (p.stepCount == 0 || p.stepCount > uint32_t(kPrDrawPassMaxSteps))
        return;
    DrawGpuPipe pipe = passPipe(f, p);
    PrGpuPipeline pipeline = readyPipeline(x, f, formatPipes(x, into.format), pipe);
    if (pipeline.id == 0)
        return;
    const DrawGpuStep& step = f->steps.data[p.step + p.stepCount - 1];
    DrawGpuPush push = beginInto(pass, into);
    push.step = p.step;
    push.steps = p.stepCount;
    prGpuCommandsSetPipeline(commands, pipeline);
    if (x->slots) {
        DrawGpuBindings bindings{};
        prGpuCommandsSetTexture(commands, DrawGpuSlot_Snapshot, x->blank, PrGpuSampler{x->samplers[0]});
        uint32_t views[kPrDrawPassMaxViews];
        uint32_t count = passViews(f, p, views);
        for (uint32_t k = 0; k < count; ++k)
            bindView(x, f, commands, bindings, DrawGpuSlot_Paint + 2 * k, views[k], kDrawGpuStepSampler);
        for (uint32_t slot = DrawGpuSlot_Coverage; slot < DrawGpuSlot_Count; ++slot)
            bindSlot(x, commands, bindings, slot, PrGpuTexture{},
                slot >= DrawGpuSlot_Paint && (slot - DrawGpuSlot_Paint) % 2 == 0 ? kDrawGpuStepSampler : 0);
    }
    prGpuCommandsSetPush(commands, &push, sizeof(push));
    prGpuPassDraw(pass, 4, 1, 0, 0);
    PrDrawPipelineStats& stats = f->stats.pipelines[statOf(pipe)];
    ++stats.draws;
    ++stats.primitives;
    PrIRect box = prIRectIntersect(step.box, into.box);
    if (!prIRectIsEmpty(box))
        stats.pixels += prIRectArea(box);
    ++f->stats.deviceDraws;
    ++f->stats.primitives;
}

// Copies the box of a Copy pass from its source surface into its surface.
void encodeCopy(DrawGpuFrame* f, const PrDrawPlan* plan, const PrDrawPlanPass& p, PrGpuCommands* commands) {
    const DrawGpuSurface& from = f->surfaces.data[p.from];
    const DrawGpuSurface& to = f->surfaces.data[p.surface];
    PrIRect fromBox = plan->surfaces[p.from].box;
    PrIRect toBox = plan->surfaces[p.surface].box;
    PrIRect box = prIRectIntersect(prIRectIntersect(p.box, fromBox), toBox);
    if (from.texture.id == 0 || to.texture.id == 0 || prIRectIsEmpty(box))
        return;
    PrUVec2 extent = boxExtent(box);
    PrGpuTextureRegion source = prGpuTextureRegion2d(
        PrUVec2{uint32_t(box.left - fromBox.left + from.at.x), uint32_t(box.top - fromBox.top + from.at.y)}, extent);
    PrGpuTextureRegion target = prGpuTextureRegion2d(
        PrUVec2{uint32_t(box.left - toBox.left + to.at.x), uint32_t(box.top - toBox.top + to.at.y)}, extent);
    PrGpuSubresources all{};
    prGpuCommandsTextureBarrier(commands, from.texture, all, PrGpuAccessFlag_ShaderRead, PrGpuAccessFlag_CopyRead);
    prGpuCommandsTextureBarrier(commands, to.texture, all, PrGpuAccessFlag_ShaderRead, PrGpuAccessFlag_CopyWrite);
    prGpuCommandsCopyTexture(commands, from.texture, &source, to.texture, &target);
    prGpuCommandsTextureBarrier(commands, from.texture, all, PrGpuAccessFlag_CopyRead, PrGpuAccessFlag_FragmentRead);
    prGpuCommandsTextureBarrier(commands, to.texture, all, PrGpuAccessFlag_CopyWrite, PrGpuAccessFlag_FragmentRead);
}

// Places the segments that the frame draws: where a buffer of segments holds their records, or else in the stream of
// `commands`, and its placements where their segments lie.
void placeSegments(DrawGpuExecutor* x, DrawGpuFrame* f, PrGpuCommands* commands) {
    RawArray<PrByteView>& parts = x->streamParts;
    RawArray<uint64_t>& offsets = x->streamOffsets;
    parts.clear();
    PrDrawImageStats& images = f->stats.images;
    for (const DrawGpuSegmentKey& k : f->segments) {
        DrawGpuSegment& s = x->segments.data[segmentIndex(x, k.id)];
        images.inPlace += s.imageReads.inPlace;
        images.extracted += s.imageReads.extracted;
        images.limited += s.imageReads.limited;
        images.premultiplied += s.imageReads.premultiplied;
        images.resolved += s.imageReads.resolved;
        if (s.store != kArrayMissing)
            s.buffer = x->stores.data[s.store].buffer.id;
        else
            parts.push(PrByteView{s.held.data, s.held.count});
    }
    if (parts.count != 0) {
        offsets.resize(parts.count);
        PrGpuBuffer buffer{};
        const PrGpuBufferUsageFlags usage = x->slots ? PrGpuBufferUsageFlag_Storage : 0;
        prGpuCommandsStreamGather(commands, parts.data, parts.count, usage, &buffer, offsets.data);
        uint32_t n = 0;
        for (const DrawGpuSegmentKey& k : f->segments) {
            DrawGpuSegment& s = x->segments.data[segmentIndex(x, k.id)];
            if (s.store != kArrayMissing)
                continue;
            s.buffer = buffer.id;
            s.base = offsets.data[n++];
            f->stats.uploadBytes += s.bytes;
        }
    }
    for (uint32_t i = 0; i < f->placements.count; ++i) {
        const DrawGpuSegment& s = x->segments.data[segmentIndex(x, f->placementIds.data[i])];
        f->placements.data[i].segment = s.buffer;
        drawGpuSegmentPlace(s, s.base, f->placements.data[i].parts);
    }
}

// Writes the frame's tables into the stream of `commands`, and fills the uniforms with where they are.
void writeData(DrawGpuExecutor* x, DrawGpuFrame* f, PrGpuCommands* commands) {
    auto view = [](const void* PR_NULLABLE bytes, size_t size) {
        return PrByteView{static_cast<const uint8_t*>(bytes), size};
    };
    const uint32_t zero = 0;
    // A part that holds nothing is a word, so that every part has an offset in the buffer.
    auto held = [&](const auto& array) {
        return array.count != 0 ? view(array.data, sizeof(*array.data) * array.count) : view(&zero, 4);
    };
    const PrByteView parts[DrawGpuFramePart_Count] = {
        view(f->views.data, sizeof(DrawGpuView) * f->views.count),
        view(f->slotViews.data, sizeof(DrawGpuView) * f->slotViews.count),
        view(f->steps.data, sizeof(DrawGpuStep) * f->steps.count),
        held(f->stepData),
        held(f->pages),
        held(f->placements),
    };
    PrGpuBuffer buffer{};
    uint64_t offsets[DrawGpuFramePart_Count];
    PrGpuBufferUsageFlags usage = x->slots ? PrGpuBufferUsageFlag_Storage : 0;
    prGpuCommandsStreamGather(commands, parts, DrawGpuFramePart_Count, usage, &buffer, offsets);
    uint64_t base = x->slots ? offsets[0] : 0;
    for (uint32_t i = 0; i < DrawGpuFramePart_Count; ++i) {
        f->uniforms.parts[i / 4].lanes[i % 4] = uint32_t(offsets[i] - base);
        f->stats.uploadBytes += parts[i].size;
    }
    for (uint32_t i = 0; i < kPrDrawStreamSamplers; ++i)
        f->uniforms.samplers[i / 4].lanes[i % 4] = x->samplers[i];
    f->uniforms.data = buffer.id;
    f->uniforms.ramps = x->encoder.ramps.buffer.id;
    f->data = buffer;
    f->dataOffset = base;
}

// Where a Turbulence step's data holds its seed (pr/draw_plan.h).
constexpr uint32_t kTurbulenceSeed = 15;

// Appends a Turbulence step's data to the frame's, with the lattice and the gradients that its seed makes in place of
// the seed, as the shaders read them, and returns where it starts.
uint32_t turbulenceData(DrawGpuFrame* f, const PrDrawPlan* plan, const PrDrawPlanStep& s) {
    uint32_t at = f->stepData.count;
    f->stepData.append(plan->stepData + s.data, kTurbulenceSeed);
    PrImageNoise* noise = alloc<PrImageNoise>();
    prImageNoise(plan->stepData[s.data + kTurbulenceSeed], noise);
    for (int32_t value : noise->lattice)
        f->stepData.push(float(value));
    f->stepData.append(&noise->gradients[0][0][0], uint32_t(sizeof(noise->gradients) / sizeof(float)));
    prMemoryFree(noise);
    return at;
}

// The widest radius of a morphology head that reads its taps itself, past which it runs in steps of three taps each
// (DrawGpuPrePass). A pass of its own costs the device about as much as reading tens of taps at each pixel, and the
// host the encoding of a pass, so a head reads at most 65 taps.
constexpr int32_t kMorphologyDirect = 32;

// Returns the rectangle beyond which a head reads its gathered input as transparent, for the operations that name one.
bool readsWithin(const DrawGpuStep& head, PrIRect* out) {
    uint32_t at = 0;
    switch (head.op) {
        case PrDrawStepOp_BlurX:
        case PrDrawStepOp_BlurY: at = 0; break;
        case PrDrawStepOp_Reduce: at = 2; break;
        case PrDrawStepOp_Convolution: at = 7; break;
        default: return false;
    }
    *out = PrIRect{
        int32_t(head.values[at]), int32_t(head.values[at + 1]), int32_t(head.values[at + 2]),
        int32_t(head.values[at + 3]),
    };
    return true;
}

// Returns a coordinate rounded down or up, within the range that a rectangle holds.
int32_t boundOf(float v, bool up) {
    float r = up ? prF32Ceil(v) : prF32Floor(v);
    return int32_t(prF32Min(prF32Max(r, -float(1 << 30)), float(1 << 30)));
}

// Returns the pixels of its gathered input that a head reads, which hold every texel that its taps weigh.
PrIRect headReads(const DrawGpuStep& head) {
    PrIRect box = head.box;
    auto outset = [&](float dx, float dy) {
        return PrIRect{
            boundOf(float(box.left) - dx, false), boundOf(float(box.top) - dy, false),
            boundOf(float(box.right) + dx, true), boundOf(float(box.bottom) + dy, true),
        };
    };
    PrIRect within{};
    if (readsWithin(head, &within))
        return within;
    const float* v = head.values;
    switch (head.op) {
        case PrDrawStepOp_Pad:
            return PrIRect{boundOf(v[0], false), boundOf(v[1], false), boundOf(v[2], true), boundOf(v[3], true)};
        case PrDrawStepOp_Offset:
            return prIRectOffset(outset(2, 2), PrIVec2{-boundOf(v[0], false), -boundOf(v[1], false)});
        case PrDrawStepOp_Shadow: {
            float sx = v[7] > 0 ? v[7] : 1;
            float sy = v[8] > 0 ? v[8] : 1;
            return PrIRect{
                boundOf((float(box.left) - v[0]) / sx - 1, false), boundOf((float(box.top) - v[1]) / sy - 1, false),
                boundOf((float(box.right) - v[0]) / sx + 1, true), boundOf((float(box.bottom) - v[1]) / sy + 1, true),
            };
        }
        case PrDrawStepOp_Expand: {
            float sx = v[0] > 0 ? v[0] : 1;
            float sy = v[1] > 0 ? v[1] : 1;
            return PrIRect{
                boundOf(float(box.left) / sx - 1, false), boundOf(float(box.top) / sy - 1, false),
                boundOf(float(box.right) / sx + 1, true), boundOf(float(box.bottom) / sy + 1, true),
            };
        }
        case PrDrawStepOp_MorphologyX: return outset(v[0] * prF32Max(v[2], 1), 0);
        case PrDrawStepOp_MorphologyY: return outset(0, v[0] * prF32Max(v[2], 1));
        case PrDrawStepOp_Displacement:
            return outset(prF32Abs(v[0]) / 2 + 1, prF32Abs(v[1]) / 2 + 1);
        default: return outset(1, 1);
    }
}

// Adds a view of a texture that the frame takes for one pass, over `box`, with a gutter, and returns it plus one.
uint32_t addGutteredView(DrawGpuExecutor* x, DrawGpuFrame* f, PrIRect box, PrGpuTexture texture, PrGpuFormat format) {
    f->views.push(DrawGpuView{
        .origin = PrIVec2{box.left, box.top},
        .extent = boxExtent(box),
        .at = PrIVec2{kGutter, kGutter},
        .size = prGpuTextureExtent(x->base.device, texture),
        .texture = texture.id,
        .single = isSingle(format) ? 1u : 0u,
    });
    return f->views.count;
}

// Returns the view, plus one, that the frame's heads read in place of none: transparent, with a gutter.
uint32_t emptyView(DrawGpuExecutor* x, DrawGpuFrame* f) {
    if (f->emptyView == 0)
        f->emptyView = addGutteredView(x, f, PrIRect{0, 0, 1, 1}, x->blank, PrGpuFormat_Rgba8);
    return f->emptyView;
}

// Gives each step pass the passes that the executor runs before it, and rewrites its head to read their results:
// - The input that its head gathers, if it is not a view of one surface with a gutter (the views that a host's texture
//   holds, of surfaces whose textures are exact, and those that read over another view or a color), or if the head
//   reads it within a rectangle that leaves out some of its box, drawn into a texture with a gutter over what the
//   head reads of it.
// - For a head that dilates or erodes by a radius past kMorphologyDirect, the steps of its run, each in a pass of its
//   own, so that the head's cost does not grow with the radius. The window of 2r + 1 pixels is the sum of windows of
//   three taps, each `stride` pixels apart, whose strides grow threefold: a window of 2h + 1 pixels widened by taps t
//   apart, for t at most 2h + 1, is one of 2(h + t) + 1. The head itself takes the last.
void addPrePasses(DrawGpuExecutor* x, DrawGpuFrame* f, const PrDrawPlan* plan) {
    f->prePasses.clear();
    f->passPre.resize(plan->passCount);
    f->passPreEnd.resize(plan->passCount);
    prMemZero(f->passPre.data, sizeof(uint32_t) * plan->passCount);
    prMemZero(f->passPreEnd.data, sizeof(uint32_t) * plan->passCount);
    f->emptyView = 0;
    RawArray<uint32_t> positions;
    positions.resize(plan->passCount);
    for (uint32_t i = 0; i < plan->passCount; ++i)
        positions.data[i] = kRenderPosition;
    for (uint32_t k = 0; k < f->order.count; ++k)
        positions.data[f->order.data[k]] = k;
    for (uint32_t i = 0; i < plan->passCount; ++i) {
        const PrDrawPlanPass& p = plan->passes[i];
        if (p.kind != PrDrawPassKind_Step || p.stepCount == 0 || p.step >= plan->stepCount)
            continue;
        uint32_t which = gatheredInput(f->steps.data[p.step].op);
        uint32_t position = positions.data[i];
        if (which > 2 || position == kRenderPosition)
            continue;
        // A pass's prepasses run before the passes that share its texture, from the first of them (the frame's
        // encoding), so their textures are busy from there.
        uint32_t start = position;
        uint32_t pack = f->surfaces.data[p.surface].pack;
        while (pack != 0 && start > 0 && f->surfaces.data[plan->passes[f->order.data[start - 1]].surface].pack == pack)
            --start;
        f->passPre.data[i] = f->prePasses.count;
        // What the head gathers: a plain view of a surface with a gutter, read in place; or else what it reads of the
        // view (headReads), flattened into a texture with a gutter.
        DrawGpuStep& head = f->steps.data[p.step];
        uint32_t input = head.inputs[which];
        PrIRect box{};
        bool plain = true;
        bool guttered = true;
        bool colored = false;
        for (uint32_t at = input; at != 0;) {
            const PrDrawPlanView& v = plan->views[at - 1];
            colored = colored || prFloat16ToFloat(v.color.a) > 0;
            plain = plain && at == input && v.under == 0 && prFloat16ToFloat(v.color.a) == 0;
            const DrawGpuSurface* s = v.surface != 0 ? &f->surfaces.data[v.surface - 1] : nullptr;
            if (s != nullptr && s->texture.id != 0) {
                PrIRect held = plan->surfaces[v.surface - 1].box;
                box = prIRectIsEmpty(box) ? held : prIRectUnion(box, held);
                guttered = guttered && s->gutter;
            }
            at = v.under;
        }
        PrIRect within{};
        bool crops = readsWithin(head, &within) && !prIRectIsEmpty(box) && !prIRectContains(within, box);
        PrIRect reads = headReads(head);
        box = colored ? reads : prIRectIntersect(box, reads);
        if (prIRectIsEmpty(box)) {
            head.inputs[which] = emptyView(x, f);
        } else if (!plain || !guttered || crops) {
            uint32_t surface = plan->views[input - 1].surface;
            PrGpuFormat format = surface != 0 ? f->surfaces.data[surface - 1].format : PrGpuFormat_Rgba16F;
            PrUVec2 extent = boxExtent(box);
            uint32_t pooled = takePooled(x, f, withGutter(extent), format, false, false, start, position);
            if (pooled == kArrayMissing) {
                f->status = PrStatus_Limit;
            } else {
                DrawGpuStep flat{.box = box, .op = PrDrawStepOp_Composite};
                flat.values[0] = float(PrDrawComposite_SourceOver);
                flat.inputs[0] = input;
                PrGpuTexture texture = x->pool.data[pooled].texture;
                f->prePasses.push(DrawGpuPrePass{.step = f->steps.count, .texture = texture, .format = format});
                f->steps.push(flat);
                f->steps.data[p.step].inputs[which] = addGutteredView(x, f, box, texture, format);
            }
        }
        // A morphology head's run.
        const DrawGpuStep morph = f->steps.data[p.step];
        bool alongX = morph.op == PrDrawStepOp_MorphologyX;
        int32_t radius = int32_t(prF32Min(prF32Max(morph.values[0], 0), float(1 << 24)));
        const DrawGpuSurface& surface = f->surfaces.data[p.surface];
        if ((alongX || morph.op == PrDrawStepOp_MorphologyY) && radius > kMorphologyDirect && surface.texture.id != 0) {
            // The strides, the last of which is the head's.
            int32_t strides[48];
            uint32_t count = 0;
            for (int32_t h = 0; h < radius; h += strides[count++])
                strides[count] = 2 * h + 1 < radius - h ? 2 * h + 1 : radius - h;
            // Each step computes what the next reads: the head's box widened by the reach of the steps after it.
            auto boxAfter = [&](int32_t reach) {
                if (alongX)
                    return PrIRect{morph.box.left - reach, morph.box.top, morph.box.right + reach, morph.box.bottom};
                return PrIRect{morph.box.left, morph.box.top - reach, morph.box.right, morph.box.bottom + reach};
            };
            PrUVec2 widest = boxExtent(boxAfter(radius - strides[0]));
            widest = withGutter(widest);
            PrGpuTexture textures[2]{};
            for (uint32_t t = 0; t < 2 && t + 1 < count; ++t) {
                uint32_t pooled = takePooled(x, f, widest, surface.format, false, false, start, position);
                if (pooled == kArrayMissing) {
                    f->status = PrStatus_Limit;
                    count = 0;
                    break;
                }
                textures[t] = x->pool.data[pooled].texture;
            }
            uint32_t read = morph.inputs[0];
            int32_t reached = 0;
            for (uint32_t k = 0; k + 1 < count; ++k) {
                reached += strides[k];
                DrawGpuStep step = morph;
                step.box = boxAfter(radius - reached);
                step.values[0] = 1;
                step.values[2] = float(strides[k]);
                step.inputs[0] = read;
                step.slots = 0;
                f->prePasses.push(DrawGpuPrePass{
                    .step = f->steps.count,
                    .texture = textures[k % 2],
                    .format = surface.format,
                });
                f->steps.push(step);
                read = addGutteredView(x, f, step.box, textures[k % 2], surface.format);
            }
            if (count != 0) {
                DrawGpuStep& rewritten = f->steps.data[p.step];
                rewritten.values[0] = 1;
                rewritten.values[2] = float(strides[count - 1]);
                rewritten.inputs[0] = read;
            }
        }
        f->passPreEnd.data[i] = f->prePasses.count;
    }
    positions.reset();
}

// Runs the passes that the executor runs before a step pass, each into its texture in a render pass of its own.
void encodePrePasses(DrawGpuExecutor* x, DrawGpuFrame* f, uint32_t first, uint32_t end, PrGpuCommands* commands) {
    for (uint32_t k = first; k < end; ++k) {
        const DrawGpuPrePass& pre = f->prePasses.data[k];
        prGpuCommandsTextureBarrier(commands, pre.texture, PrGpuSubresources{}, PrGpuAccessFlag_ShaderRead,
            PrGpuAccessFlag_ColorAttachment);
        PrGpuPassDesc desc = prGpuPassDescColor(pre.texture, PrGpuLoad_Clear, PrColor{});
        desc.name = "draw step input";
        PrGpuPass* pass = prGpuPassBegin(commands, &desc);
        ++f->stats.devicePasses;
        bindFrame(x, f, commands);
        const DrawGpuStep& step = f->steps.data[pre.step];
        PrUVec2 extent = boxExtent(step.box);
        DrawGpuInto into{
            .box = step.box,
            .at = PrIVec2{kGutter, kGutter},
            .scissor = PrIRect{kGutter, kGutter, kGutter + int32_t(extent.x), kGutter + int32_t(extent.y)},
            .format = pre.format,
            .single = isSingle(pre.format),
        };
        PrDrawPlanPass one{};
        one.kind = PrDrawPassKind_Step;
        one.step = pre.step;
        one.stepCount = 1;
        encodeStep(x, f, one, pass, into);
        prGpuPassEnd(pass);
        prGpuCommandsTextureBarrier(commands, pre.texture, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
            PrGpuAccessFlag_FragmentRead);
    }
}

// The views and steps as the shaders read them.
void buildTables(DrawGpuExecutor* x, DrawGpuFrame* f, const PrDrawPlan* plan) {
    f->views.clear();
    for (uint32_t i = 0; i < plan->viewCount; ++i) {
        const PrDrawPlanView& v = plan->views[i];
        DrawGpuView g{};
        g.color = v.color;
        g.under = v.under;
        if (v.surface != 0) {
            const PrDrawPlanSurface& s = plan->surfaces[v.surface - 1];
            const DrawGpuSurface& t = f->surfaces.data[v.surface - 1];
            g.origin = PrIVec2{s.box.left, s.box.top};
            g.at = t.at;
            g.texture = t.texture.id;
            g.size = t.size;
            g.single = isSingle(t.format) ? 1 : 0;
            if (t.texture.id != 0)
                g.extent = boxExtent(s.box);
        }
        f->views.push(g);
    }
    f->slotViews.clear();
    for (uint32_t i = 0; i < plan->slotCount; ++i)
        f->slotViews.push(f->views.data[plan->slots[i]]);
    f->steps.clear();
    f->stepData.clear();
    f->stepData.append(plan->stepData, plan->stepDataCount);
    for (uint32_t i = 0; i < plan->stepCount; ++i) {
        const PrDrawPlanStep& s = plan->steps[i];
        DrawGpuStep g{};
        g.box = s.box;
        prMemCopy(g.values, s.values, sizeof(g.values));
        for (uint32_t k = 0; k < 3; ++k)
            g.inputs[k] = s.inputs[k];
        g.data = s.data;
        g.dataCount = s.dataCount;
        if (s.op == PrDrawStepOp_Turbulence && s.dataCount >= kTurbulenceSeed + 1)
            g.data = turbulenceData(f, plan, s);
        g.op = s.op;
        g.flags = s.flags;
        f->steps.push(g);
    }
    addPrePasses(x, f, plan);
    // Each input's view is bound to the pair of slots of its place among the views of its pass.
    for (uint32_t i = 0; i < plan->passCount; ++i) {
        const PrDrawPlanPass& p = plan->passes[i];
        if (p.kind != PrDrawPassKind_Step || p.stepCount > uint32_t(kPrDrawPassMaxSteps) ||
                p.step + p.stepCount > f->steps.count)
            continue;
        uint32_t views[kPrDrawPassMaxViews];
        uint32_t count = passViews(f, p, views);
        for (uint32_t s = p.step; s < p.step + p.stepCount; ++s) {
            DrawGpuStep& g = f->steps.data[s];
            for (uint32_t k = 0; k < 3; ++k) {
                uint32_t at = 0;
                while (at < count && views[at] != g.inputs[k])
                    ++at;
                g.slots |= (at < count ? at : 0) << (2 * k);
            }
        }
    }
}

// The surfaces' formats, their writers, the surfaces that Image paints sample and those that steps gather.
void describeSurfaces(DrawGpuExecutor* x, DrawGpuFrame* f, const PrDrawPlan* plan) {
    f->surfaces.clear();
    for (uint32_t i = 0; i < plan->surfaceCount; ++i)
        f->surfaces.push(DrawGpuSurface{.format = surfaceFormat(plan, plan->surfaces[i])});
    for (uint32_t i = 0; i < plan->passCount; ++i) {
        const PrDrawPlanPass& p = plan->passes[i];
        DrawGpuSurface& g = f->surfaces.data[p.surface];
        ++g.writers;
        g.lastDraw = i + 1;
        g.hostDrawn = g.hostDrawn || (p.flags & PrDrawPassFlag_Beneath) != 0;
        // A snapshot holds texels of its source, so it is of its source's format.
        if (p.kind == PrDrawPassKind_Copy)
            g.format = f->surfaces.data[p.from].format;
        if (p.kind != PrDrawPassKind_Step || p.stepCount == 0 || p.step >= plan->stepCount)
            continue;
        uint32_t which = gatheredInput(plan->steps[p.step].op);
        uint32_t input = which <= 2 ? plan->steps[p.step].inputs[which] : 0;
        if (input != 0 && input < uint32_t(kPrDrawStepInputEarlier) && plan->views[input - 1].surface != 0)
            f->surfaces.data[plan->views[input - 1].surface - 1].gathered = true;
    }
    for (uint32_t i = 0; i < plan->passCount; ++i) {
        const PrDrawPlanPass& p = plan->passes[i];
        uint32_t at = p.kind == PrDrawPassKind_Draw ? segmentIndex(x, p.id) : kArrayMissing;
        if (at == kArrayMissing)
            continue;
        for (uint32_t slot : x->segments.data[at].sampledSlots) {
            const PrDrawPlanView& v = plan->views[plan->slots[p.firstSlot + slot - 1]];
            if (v.surface != 0)
                f->surfaces.data[v.surface - 1].sampled = true;
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// The executor's functions

// The spans of a prepare's work, in one allocation with their entries, until the host's function takes their times.
struct DrawGpuTiming {
    PrDrawGpuTimesFn times;
    void* PR_NULLABLE context;
    uint32_t count;                 // entries, grouped by span
    uint32_t untimed;               // spans that the device did not time
    DrawGpuTimed* timed;
};

// Adds up the times of a prepare's spans by what they were for, and hands them to the host. Called on the device's
// thread.
void timingDone(void* PR_NULLABLE context, const PrGpuSpanTime* PR_NULLABLE spans, uint32_t count) {
    DrawGpuTiming* t = static_cast<DrawGpuTiming*>(context);
    if (spans == nullptr) {
        t->times(t->context, nullptr);
        prMemoryFree(t);
        return;
    }
    PrDrawGpuTimes times{.untimed = t->untimed};
    for (uint32_t i = 0; i < t->count;) {
        uint32_t span = t->timed[i].span;
        uint32_t end = i + 1;
        while (end < t->count && t->timed[end].span == span)
            ++end;
        double share = span < count ? spans[span].share * 1e3 / double(end - i) : 0;
        for (; i < end; ++i) {
            PrDrawSurfaceCause cause = t->timed[i].cause;
            (cause == kTimedData ? times.data : times.surfaces[cause]) += share;
        }
    }
    t->times(t->context, &times);
    prMemoryFree(t);
}

// Hands the prepare's spans to the command buffer, for their times once its work is done.
void timingSubmit(DrawGpuFrame* f, const PrDrawTarget* target, uint32_t untimed) {
    if (f->timed.count == 0 && untimed == 0)
        return;
    size_t bytes = sizeof(DrawGpuTiming) + sizeof(DrawGpuTimed) * f->timed.count;
    uint8_t* block = static_cast<uint8_t*>(prMemoryAlloc(bytes));
    DrawGpuTiming* t = reinterpret_cast<DrawGpuTiming*>(block);
    *t = DrawGpuTiming{
        .times = target->times,
        .context = target->timesContext,
        .count = f->timed.count,
        .untimed = untimed,
        .timed = reinterpret_cast<DrawGpuTimed*>(block + sizeof(DrawGpuTiming)),
    };
    prMemCopy(t->timed, f->timed.data, sizeof(DrawGpuTimed) * f->timed.count);
    prGpuCommandsOnSpans(target->commands, timingDone, t);
}

PrStatus framePrepare(PrDrawExecutorFrame* frame, const PrDrawPlan* plan, const PrDrawTarget* target) {
    DrawGpuFrame* f = reinterpret_cast<DrawGpuFrame*>(frame);
    DrawGpuExecutor* x = f->executor;
    PrGpuCommands* commands = target->commands;
    f->stats = PrDrawStats{};
    f->prepared = false;
    f->status = PrStatus_Ok;
    ++x->prepares;
    x->encodedBytes = 0;
    releaseKeyed(x, f->kept, plan->releases, plan->releaseCount);
    returnPooled(x, f);
    trimPool(x);
    f->status = syncPages(x, f, plan);
    PrStatus segments = takeSegments(x, f, plan);
    f->status = segments != PrStatus_Ok ? segments : f->status;
    f->stats.uploadBytes += x->encodedBytes;
    describeSurfaces(x, f, plan);
    schedule(x, f, plan);
    assignTextures(x, f, plan, target);
    buildTables(x, f, plan);
    gatherDraws(x, f, plan);
    releasePrevious(x, f);
    // A plan prepared again draws with the pipelines that its first prepare asked for. Until they draw, the frame
    // records nothing into the commands: what it did so far went to the device, and holds for its next prepare.
    if (plan->id != f->planId)
        askPipelines(x, f, plan);
    f->planId = plan->id;
    if (plan->id != f->drawable && f->status == PrStatus_Ok) {
        PrStatus draws = pipelinesDraw(x, f);
        if (draws == PrStatus_Pending)
            return prGpuDeviceIsLost(x->base.device) ? PrStatus_Lost : PrStatus_Pending;
        f->status = draws;
        f->drawable = draws == PrStatus_Ok ? plan->id : 0;
    }
    prGpuCommandsPushGroup(commands, "draw prepare");
    // Each run of work that one render pass holds is a span, while the host times the prepare: the frame's data, each
    // copy, and each render pass with the prepasses and mipmaps of its surfaces.
    bool timing = target->times != nullptr &&
        (prGpuDeviceInfo(x->base.device).features & PrGpuFeatureFlag_SpanTimestamps) != 0;
    f->timed.clear();
    uint32_t untimed = 0;
    uint32_t span = kPrGpuSpanUntimed;
    bool spanOpen = false;
    auto beginSpan = [&](PrDrawSurfaceCause cause) {
        if (!timing)
            return;
        if (!spanOpen) {
            span = prGpuCommandsBeginSpan(commands);
            spanOpen = true;
            untimed += span == kPrGpuSpanUntimed ? 1 : 0;
        }
        if (span != kPrGpuSpanUntimed)
            f->timed.push(DrawGpuTimed{.span = span, .cause = cause});
    };
    auto endSpan = [&]() {
        if (!spanOpen)
            return;
        prGpuCommandsEndSpan(commands);
        spanOpen = false;
    };
    beginSpan(kTimedData);
    placeSegments(x, f, commands);
    writeData(x, f, commands);
    endSpan();
    f->prepared = true;
    bindFrame(x, f, commands);
    // The passes, as the frame's order runs them. Consecutive passes into one shared texture are one render pass.
    PrGpuPass* open = nullptr;
    PrGpuTexture openTexture{};
    uint32_t openPack = 0;
    auto close = [&]() {
        if (open == nullptr)
            return;
        prGpuPassEnd(open);
        prGpuCommandsTextureBarrier(commands, openTexture, PrGpuSubresources{}, PrGpuAccessFlag_ColorAttachment,
            PrGpuAccessFlag_FragmentRead);
        open = nullptr;
        openPack = 0;
    };
    // The prepasses of a pass run before it, and those of the passes that share a texture before its render pass
    // begins, which clears it.
    uint32_t prepared = 0;
    for (uint32_t k = 0; k < f->order.count; ++k) {
        uint32_t i = f->order.data[k];
        const PrDrawPlanPass& p = plan->passes[i];
        const PrDrawPlanSurface& s = plan->surfaces[p.surface];
        const DrawGpuSurface& g = f->surfaces.data[p.surface];
        if (open != nullptr && (g.pack == 0 || g.pack != openPack)) {
            close();
            endSpan();
        }
        beginSpan(s.cause);
        if (p.kind == PrDrawPassKind_Copy) {
            encodeCopy(f, plan, p, commands);
            endSpan();
            continue;
        }
        if (k >= prepared) {
            prepared = k + 1;
            while (g.pack != 0 && prepared < f->order.count &&
                    f->surfaces.data[plan->passes[f->order.data[prepared]].surface].pack == g.pack)
                ++prepared;
            for (uint32_t m = k; m < prepared; ++m)
                encodePrePasses(x, f, f->passPre.data[f->order.data[m]], f->passPreEnd.data[f->order.data[m]], commands);
        }
        if (g.texture.id == 0) {
            if (open == nullptr)
                endSpan();
            continue;
        }
        if (open == nullptr) {
            prGpuCommandsTextureBarrier(commands, g.texture, PrGpuSubresources{}, PrGpuAccessFlag_ShaderRead,
                PrGpuAccessFlag_ColorAttachment);
            bool clear = g.pack != 0 || p.kind == PrDrawPassKind_Step || (p.flags & PrDrawPassFlag_Clear) != 0;
            PrGpuPassDesc desc = prGpuPassDescColor(g.texture, clear ? PrGpuLoad_Clear : PrGpuLoad_Keep, PrColor{});
            desc.name = g.pack != 0 ? "draw shared surfaces" : "draw surface";
            open = prGpuPassBegin(commands, &desc);
            openTexture = g.texture;
            openPack = g.pack;
            ++f->stats.devicePasses;
            bindFrame(x, f, commands);
        }
        PrUVec2 extent = prGpuPassExtent(open);
        DrawGpuInto into{
            .box = s.box,
            .at = g.at,
            .scissor = prIRectIntersect(prIRectAt(g.at, boxExtent(s.box)),
                PrIRect{0, 0, int32_t(extent.x), int32_t(extent.y)}),
            .format = g.format,
            .single = isSingle(g.format),
        };
        if ((p.flags & PrDrawPassFlag_Beneath) != 0 && target->beneath != nullptr &&
                target->beneath->kind == PrDrawBeneathKind_Draw && target->beneath->draw != nullptr) {
            // The host draws first, in the same pass, and may leave any state.
            target->beneath->draw(target->beneath->context, open, s.box);
            bindFrame(x, f, commands);
        }
        if (p.kind == PrDrawPassKind_Step)
            encodeStep(x, f, p, open, into);
        else
            encodeDraws(x, f, plan, i, open, into);
        if (g.pack == 0)
            close();
        // A surface with mip levels fills them after the last pass that draws it.
        if ((s.flags & PrDrawSurfaceFlag_Mipmapped) != 0 && g.lastDraw == i + 1) {
            close();
            prGpuCommandsGenerateMipmaps(commands, g.texture, PrGpuAccessFlag_FragmentRead);
            bindFrame(x, f, commands);
        }
        if (open == nullptr)
            endSpan();
    }
    close();
    endSpan();
    prGpuCommandsPopGroup(commands);
    if (timing)
        timingSubmit(f, target, untimed);
    // The statistics of the executor's work.
    for (uint32_t k = 0; k < kDrawGpuStats; ++k)
        f->stats.pipelines[k].name = PrStringView(statName(k));
    f->stats.pipelineCount = kDrawGpuStats;
    for (const DrawGpuNeeds& n : f->needs)
        f->stats.devicePipelines += n.pipes.count;
    for (const DrawGpuNeeds& n : f->asks) {
        DrawGpuFormatPipes& pipes = formatPipes(x, n.format);
        for (DrawGpuPipe pipe : n.pipes)
            f->stats.compilingPipelines += pipeState(x, pipes, pipe) == PrGpuPipelineState_Ready ? 0 : 1;
    }
    bool tiles = false;
    for (const DrawGpuSegmentKey& k : f->segments)
        tiles = tiles || x->segments.data[segmentIndex(x, k.id)].coverages.count != 0;
    f->stats.devicePipelines += tiles ? 1u : 0u;
    for (const DrawGpuPooled& p : x->pool) {
        if (p.texture.id != 0)
            f->stats.surfaceBytes += textureBytes(p.extent, p.format, p.mipmapped);
    }
    if (prGpuDeviceIsLost(x->base.device))
        f->status = PrStatus_Lost;
    return f->status;
}

void frameRender(PrDrawExecutorFrame* frame, const PrDrawPlan* plan, PrGpuPass* pass, PrIVec2 origin) {
    DrawGpuFrame* f = reinterpret_cast<DrawGpuFrame*>(frame);
    DrawGpuExecutor* x = f->executor;
    if (!f->prepared || plan->extent.x == 0 || plan->extent.y == 0)
        return;
    PrUVec2 extent = prGpuPassExtent(pass);
    PrIRect whole{0, 0, int32_t(extent.x), int32_t(extent.y)};
    PrIRect scissor = prIRectIntersect(prIRectAt(origin, plan->extent), whole);
    if (prIRectIsEmpty(scissor))
        return;
    PrGpuCommands* commands = prGpuPassCommands(pass);
    bindFrame(x, f, commands);
    DrawGpuInto into{
        .box = PrIRect{0, 0, int32_t(plan->extent.x), int32_t(plan->extent.y)},
        .at = origin,
        .scissor = scissor,
        .format = prGpuPassFormats(pass).color[0],
        .single = false,
    };
    for (uint32_t i = 0; i < plan->passCount; ++i) {
        const PrDrawPlanPass& p = plan->passes[i];
        if ((p.flags & PrDrawPassFlag_Render) == 0)
            continue;
        if (p.kind == PrDrawPassKind_Step)
            encodeStep(x, f, p, pass, into);
        else if (p.kind == PrDrawPassKind_Draw)
            encodeDraws(x, f, plan, i, pass, into);
    }
    prGpuPassSetViewport(pass, PrRect{0, 0, float(extent.x), float(extent.y)}, 0, 1);
    prGpuPassSetScissor(pass, whole);
}

void frameStats(const PrDrawExecutorFrame* frame, PrDrawStats* out) {
    const DrawGpuFrame* f = reinterpret_cast<const DrawGpuFrame*>(frame);
    out->devicePasses = f->stats.devicePasses + 1;
    out->deviceDraws = f->stats.deviceDraws;
    out->primitives = f->stats.primitives;
    out->uploadBytes = f->stats.uploadBytes;
    out->surfaceBytes = f->stats.surfaceBytes;
    out->images = f->stats.images;
    out->devicePipelines = f->stats.devicePipelines;
    out->compilingPipelines = f->stats.compilingPipelines;
    out->pipelineCount = f->stats.pipelineCount;
    for (uint32_t k = 0; k < f->stats.pipelineCount; ++k)
        out->pipelines[k] = f->stats.pipelines[k];
}

void frameDestroy(PrDrawExecutorFrame* frame) {
    DrawGpuFrame* f = reinterpret_cast<DrawGpuFrame*>(frame);
    DrawGpuExecutor* x = f->executor;
    returnPooled(x, f);
    releaseSegments(x, f);
    for (const DrawGpuKeyed& k : f->kept.textures)
        returnKept(x, k);
    f->kept.textures.reset();
    f->kept.index.reset();
    f->segments.reset();
    f->previous.reset();
    RawArray<DrawGpuNeeds>* const lists[] = {&f->needs, &f->asks};
    for (RawArray<DrawGpuNeeds>* list : lists) {
        for (DrawGpuNeeds& n : *list)
            n.pipes.reset();
        list->reset();
    }
    f->surfaces.reset();
    f->packs.reset();
    f->order.reset();
    f->timed.reset();
    f->views.reset();
    f->prePasses.reset();
    f->passPre.reset();
    f->passPreEnd.reset();
    f->slotViews.reset();
    f->steps.reset();
    f->stepData.reset();
    f->pages.reset();
    f->placements.reset();
    f->placementIds.reset();
    f->draws.reset();
    f->passDraws.reset();
    prMemoryFree(f);
}

PrDrawExecutorFrame* frameCreate(PrDrawExecutor* executor) {
    DrawGpuFrame* f = allocZeroed<DrawGpuFrame>();
    f->executor = reinterpret_cast<DrawGpuExecutor*>(executor);
    f->base.destroyFn = frameDestroy;
    f->base.prepareFn = framePrepare;
    f->base.renderFn = frameRender;
    f->base.statsFn = frameStats;
    return &f->base;
}

void executorDestroy(PrDrawExecutor* executor) {
    DrawGpuExecutor* x = reinterpret_cast<DrawGpuExecutor*>(executor);
    PrGpuDevice* device = x->base.device;
    for (DrawGpuPooled& p : x->pool)
        prGpuTextureRelease(device, p.texture);
    x->pool.reset();
    x->candidates.reset();
    x->emptySlots.reset();
    for (DrawGpuPage& p : x->pages)
        prGpuTextureRelease(device, p.texture);
    x->pages.reset();
    for (DrawGpuSegment& s : x->segments)
        drawGpuSegmentRelease(x->encoder, s);
    x->segments.reset();
    x->segmentIds.reset();
    for (const DrawGpuStore& store : x->stores)
        prGpuBufferRelease(device, store.buffer);
    x->stores.reset();
    x->records.reset();
    x->streamParts.reset();
    x->streamOffsets.reset();
    x->moving.reset();
    for (DrawGpuFormatPipes& p : x->pipes) {
        for (PrGpuPipeline pipeline : p.pipelines)
            prGpuPipelineRelease(device, pipeline);
        p.pipes.reset();
        p.index.reset();
        p.pipelines.reset();
        p.ready.reset();
    }
    x->pipes.reset();
    prGpuTextureRelease(device, x->blank);
    prGpuTextureRelease(device, x->white);
    prGpuPipelineRelease(device, x->tiles);
    prGpuShaderLibraryDestroy(x->library);
    drawGpuEncoderReset(x->encoder);
    prRectPackDestroy(x->packer);
    prMemoryFree(x);
}

} // namespace

PrStatus drawGpuExecutorCreate(PrGpuDevice* device, const PrDrawGpuOptions* PR_NULLABLE options,
        PrDrawExecutor* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (prGpuDeviceIsLost(device))
        return PrStatus_Lost;
    const PrGpuDeviceInfo& info = prGpuDeviceInfo(device);
    // A device without bindless runs the shaders of slots, and so does one with it in a build that has none for its
    // backend's targets.
    struct Shaders {
        const unsigned char* PR_NULLABLE data;
        uint64_t size;
    } shaders{};
    bool slots = true;
#if defined(PR_DRAW_GPU_HAS_BINDLESS)
    if ((info.features & PrGpuFeatureFlag_Bindless) != 0) {
        shaders = {kDrawGpuProgramShaders, sizeof(kDrawGpuProgramShaders)};
        slots = false;
    }
#endif
#if defined(PR_DRAW_GPU_HAS_SLOTS)
    if (slots) {
        if (info.maxBufferSlots < 3 || info.maxTextureSlots < DrawGpuSlot_Count)
            return PrStatus_NotSupported;
        shaders = {kDrawGpuProgramSlotShaders, sizeof(kDrawGpuProgramSlotShaders)};
    }
#endif
    if (shaders.data == nullptr)
        return PrStatus_NotSupported;
    PrGpuShaderLibrary* library = nullptr;
    PrStatus status = prGpuShaderLibraryCreate(device, shaders.data, shaders.size, &library);
    if (status != PrStatus_Ok)
        return status;
    DrawGpuExecutor* x = allocZeroed<DrawGpuExecutor>();
    x->openStore = kArrayMissing;
    x->library = library;
    x->reference = options != nullptr ? options->reference : 0;
    x->slots = slots;
    x->targetReads = (info.features & PrGpuFeatureFlag_TargetReads) != 0 &&
        (x->reference & PrDrawGpuReferenceFlag_Snapshots) == 0;
    x->orderedReads = (info.features & PrGpuFeatureFlag_OrderedTargetReads) != 0;
    x->pipelineWait = (info.features & PrGpuFeatureFlag_PipelineWait) != 0;
    x->base.destroyFn = executorDestroy;
    x->base.name = "gpu";
    x->base.device = device;
    x->base.frameCreateFn = frameCreate;
    x->base.capabilities.maxSurfaceSide = info.maxTextureSize;
    if (x->targetReads)
        x->base.capabilities.flags |= PrDrawExecutorFlag_ReadsDestination;
    PrGpuTextureUsageFlags rendered = PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget;
    if (prGpuDeviceSupportsFormat(device, PrGpuFormat_R16F, rendered))
        x->base.capabilities.flags |= PrDrawExecutorFlag_AlphaSurfaces;
    drawGpuEncoderInit(x->encoder, device);
    x->encoder.slots = slots;
    // How the streams lower and order instances for it: runs that read the target, where the device does not order
    // reads within a draw, hold disjoint pixels.
    x->base.capabilities.flags |= (slots ? PrDrawExecutorFlag_StreamSlots : 0) |
        ((x->reference & PrDrawGpuReferenceFlag_Order) != 0 ? PrDrawExecutorFlag_StreamUnordered : 0) |
        ((x->reference & PrDrawGpuReferenceFlag_Whole) != 0 ? PrDrawExecutorFlag_StreamWhole : 0) |
        (x->targetReads && !x->orderedReads ? PrDrawExecutorFlag_StreamReadsApart : 0);
    x->genericOnly = (x->reference & PrDrawGpuReferenceFlag_Generic) != 0;
    PrRectPackDesc pack = prRectPackDescDefault(PrUVec2{kPackSize, kPackSize});
    pack.gutter = uint32_t(kGutter);
    x->packer = prRectPackCreate(&pack);
    // The texture of the slots that a draw does not read, transparent, which is also a view of one transparent pixel
    // with its gutter (emptyView).
    constexpr uint32_t kBlankSide = 1 + 2 * kGutter;
    PrGpuTextureDesc blank =
        prGpuTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{kBlankSide, kBlankSide}, PrGpuTextureUsageFlag_Sampled);
    blank.name = "draw blank";
    status = prGpuTextureCreate(device, &blank, &x->blank);
    if (status == PrStatus_Ok) {
        const uint8_t transparent[4 * kBlankSide * kBlankSide] = {};
        prGpuTextureWrite(device, x->blank, PrIVec2{0, 0},
            PrPixelView{transparent, 4 * kBlankSide, {kBlankSide, kBlankSide}});
    }
    PrGpuTextureDesc white = prGpuTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{1, 1}, PrGpuTextureUsageFlag_Sampled);
    white.name = "draw white";
    if (status == PrStatus_Ok)
        status = prGpuTextureCreate(device, &white, &x->white);
    if (status == PrStatus_Ok) {
        const uint8_t opaque[4] = {255, 255, 255, 255};
        prGpuTextureWrite(device, x->white, PrIVec2{0, 0}, PrPixelView{opaque, 4, {1, 1}});
        x->encoder.white = x->white.id;
    }
    // By PrDrawStreamAddress.
    const PrGpuAddress modes[PrDrawStreamAddress_Count] = {
        PrGpuAddress_Clamp,
        PrGpuAddress_Repeat,
        PrGpuAddress_Mirror,
    };
    for (uint32_t i = 0; i < kPrDrawStreamSamplers && status == PrStatus_Ok; ++i) {
        uint32_t pair = i % kPrDrawStreamAnisotropicSamplers;
        bool nearest = i >= kPrDrawStreamNearestSamplers;
        PrGpuFilter filter = nearest ? PrGpuFilter_Nearest : PrGpuFilter_Linear;
        PrGpuSamplerDesc desc = prGpuSamplerDescDefault(filter, modes[pair / PrDrawStreamAddress_Count]);
        desc.address[1] = modes[pair % PrDrawStreamAddress_Count];
        // The anisotropic samplers read every level, and the others the first alone.
        if (i >= kPrDrawStreamAnisotropicSamplers && !nearest)
            desc.maxAnisotropy = kPrDrawMaxAnisotropy;
        else
            desc.maxLod = 0;
        PrGpuSampler sampler{};
        status = prGpuSamplerIntern(device, &desc, &sampler);
        x->samplers[i] = sampler.id;
    }
    if (status != PrStatus_Ok) {
        executorDestroy(&x->base);
        return status;
    }
    *out = &x->base;
    return PrStatus_Ok;
}

} // namespace pr_impl
