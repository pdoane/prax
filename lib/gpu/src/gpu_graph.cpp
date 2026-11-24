// Render graphs: a frame's passes and resources, the dependencies between the passes, their order, and the walk over
// that order that lends device textures and buffers and records barriers.

#include "pr/gpu_graph.h"

#include "pr/alloc.h"
#include "pr/arena.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/gpu_ray.h"
#include "pr/mem.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"

namespace pr_impl {

namespace {

// Indices into a graph's passes, resources, uses, edges and lent device resources, and into a walk's written ranges.
typedef uint32_t PassIndex;
typedef uint32_t ResourceIndex;
typedef uint32_t UseIndex;
typedef uint32_t EdgeIndex;
typedef uint32_t LentIndex;
typedef uint32_t WrittenIndex;

// No element, for each of the indices.
constexpr uint32_t kNone = UINT32_MAX;

// The number of frames that a lent device texture or buffer may stay unused before the graph destroys it.
constexpr uint32_t kIdleFrames = 8;

// The alignment of the memory that prGpuGraphAlloc gives out.
constexpr size_t kAllocAlignment = 16;

// A range of a buffer's bytes.
struct Range {
    uint64_t offset;
    uint64_t size;
};

// The range of a use that covers a whole resource.
constexpr Range kWholeRange{0, UINT64_MAX};

// The kinds of a frame's resources.
enum {
    ResourceKind_Buffer,
    ResourceKind_Texture,
    ResourceKind_Structure,     // an acceleration structure, which only an import adds
};
typedef uint8_t ResourceKind;

// A texture, a buffer or an acceleration structure of the frame.
struct Resource {
    bool isTexture;
    bool isStructure;
    bool isFrame;               // a resource of the frame, which the graph lends a device texture or buffer
    bool isLeft;                // a result of the frame, which the graph leaves in `left`

    // The caller's texture or buffer. For a resource of the frame, it is the device texture or buffer that the resource
    // holds while the graph records its uses, and zero otherwise.
    PrGpuTexture texture;
    PrGpuBuffer buffer;
    PrGpuStructure structure;

    PrGpuAccessFlags accesses;  // the accesses that an imported resource is in when the graph is recorded
    PrGpuAccessFlags left;

    // A resource of the frame: the description of its kind, and its bytes, which are a buffer's size or the bytes of a
    // texture's first level.
    PrGpuTextureDesc textureDesc;
    PrGpuBufferDesc bufferDesc;
    uint64_t bytes;

    // The uses of the resource, in the order that their passes were added, linked through Use::nextOfResource.
    UseIndex firstUse;
    UseIndex lastUse;

    uint32_t users;             // the recorded passes that use the resource
};

// A pass's use of a resource.
struct Use {
    PassIndex pass;
    ResourceIndex resource;
    PrGpuAccessFlags accesses;
    Range range;                // of a buffer. A texture's use covers the whole texture.
    UseIndex nextOfPass;        // the pass's next use, in the order that they were declared, or none
    UseIndex nextOfResource;
};

// A pass that draws, or work outside any pass.
struct Pass {
    PrStringView name;
    bool draws;                 // true if the pass has attachments and `draw`, false if it has `record`
    bool isRecorded;            // a result of the frame depends on the pass
    PrGpuGraphPassDesc desc;
    PrGpuGraphDrawFn PR_NULLABLE draw;
    PrGpuGraphRecordFn PR_NULLABLE record;
    void* PR_NULLABLE context;

    // The pass's uses, linked through Use::nextOfPass.
    UseIndex firstUse;
    UseIndex lastUse;

    EdgeIndex firstEdge;        // the edges from the pass, linked through Edge::nextFrom
};

// A dependency: `to` is recorded after `from`.
struct Edge {
    PassIndex from;
    PassIndex to;
    bool keeps;                 // `from` is recorded if `to` is, because `to` depends on what `from` did
    EdgeIndex nextFrom;
};

// A device texture or buffer that the graph lends to the frame's resources of its kind.
struct Lent {
    bool isTexture;

    // The description of its kind, without a name, and the device's texture or buffer.
    PrGpuTextureDesc textureDesc;
    PrGpuBufferDesc bufferDesc;
    PrGpuTexture texture;
    PrGpuBuffer buffer;

    bool isHeld;                // a resource of the frame holds it now
    bool isUsed;                // a resource of this frame has held it
    PrGpuAccessFlags accesses;  // the accesses that the last resource to hold it left it in
    uint32_t idleFrames;
};

// A range that a pass of a walk has written, in the list of its resource's written ranges.
struct Written {
    Range range;
    WrittenIndex next;
};

struct TimingSink;

// The pass times of one frame, in one allocation: the times, then their names' bytes.
struct FrameTimes {
    TimingSink* sink;
    uint32_t count;             // the passes recorded with spans
    uint32_t capacity;
    uint32_t nameBytes;         // the bytes of names written
    PrGpuGraphPassTime* times;  // by span
    char* names;
};

// Where the device's thread leaves the times of each frame whose work is done, for the graph's next prGpuGraphBegin.
// The graph and each frame in flight hold a reference, so a frame that completes after the graph's destruction is
// dropped safely.
struct TimingSink {
    Atomic<uint32_t> references;
    PrMutex mutex;
    FrameTimes* PR_NULLABLE pending;    // under the mutex
    uint64_t doneFrames;                // under the mutex
};

// A graph: the frame that is being built, and what outlives a frame.
struct GpuGraph {
    PrGpuDevice* device;
    PrGpuGraphPriority priority;
    uint16_t generation;        // of the frame, which the ids of its textures, buffers and passes carry
    bool isRecorded;            // the frame's graph has been recorded, so nothing more is added to it

    RawArray<Resource> resources;
    RawArray<Pass> passes;
    RawArray<Use> uses;
    RawArray<Edge> edges;
    RawArray<PrGpuGraphError> errors;
    RawArray<Written> written;  // the written ranges of the walk under way

    RawArray<Lent> lent;

    // The frame's memory. The graph keeps its pages from frame to frame.
    Arena frame;

    // The timing of passes: what the frames time, the sink of their times, made when timing is first turned on, and the
    // latest times taken from it.
    PrGpuGraphTiming timing;
    TimingSink* PR_NULLABLE sink;
    FrameTimes* PR_NULLABLE latest;
    uint64_t timedFrames;
};

// What a walk has done to a resource so far.
struct ResourceState {
    PrGpuAccessFlags accesses;
    WrittenIndex written;       // the ranges that passes have written since the last barrier
    uint32_t remaining;         // the recorded passes that are still to use the resource
    LentIndex lent;             // the device texture or buffer that a resource of the frame holds, or none
    bool isBegun;               // a pass has used the resource of the frame
    bool isWritten;             // a pass has written the resource
    bool isFresh;               // the device texture or buffer holds nothing that the frame needs yet
    bool isAbsent;              // the resource has no device texture or buffer, so no pass that uses it is recorded
};

// A walk over the recorded passes in their order: the accesses that each pass finds its resources in, the barriers that
// it needs, and the device textures and buffers that the frame's resources hold.
struct Walk {
    GpuGraph* graph;
    PrGpuCommands* commands;
    const PassIndex* order;     // the recorded passes. The walk reads the passes after the one that it is at, too.
    uint32_t count;
    ResourceState* states;         // by resource
    PrGpuGraphStats stats;         // what the walk recorded
    FrameTimes* PR_NULLABLE times; // the names of the passes that the walk times, or null
};

// Returns the bytes of the first level of a texture of `desc`.
uint64_t textureBytes(const PrGpuTextureDesc& desc) {
    uint64_t bytes = prGpuFormatLevelBytes(desc.format, PrUVec2{desc.extent.width, desc.extent.height});
    return bytes * desc.extent.depth * desc.samples;
}

// Returns true if two descriptions make textures that may stand in for each other. Their names do not matter.
bool sameTexture(const PrGpuTextureDesc& a, const PrGpuTextureDesc& b) {
    return a.kind == b.kind && a.format == b.format && a.usage == b.usage && a.levels == b.levels &&
        a.samples == b.samples && a.extent.width == b.extent.width && a.extent.height == b.extent.height &&
        a.extent.depth == b.extent.depth;
}

// Returns true if two descriptions make buffers that may stand in for each other: their sizes, usages and memories are
// equal. Their names do not matter.
bool sameBuffer(const PrGpuBufferDesc& a, const PrGpuBufferDesc& b) {
    return a.size == b.size && a.usage == b.usage && a.memory == b.memory;
}

// Returns true if a lent device texture or buffer may stand in for the one that a resource of the frame describes.
bool fits(const Lent& lent, const Resource& resource) {
    if (lent.isTexture != resource.isTexture)
        return false;
    if (lent.isTexture)
        return sameTexture(lent.textureDesc, resource.textureDesc);
    return sameBuffer(lent.bufferDesc, resource.bufferDesc);
}

// Drops the graph's reference to a lent device texture or buffer.
void releaseLent(PrGpuDevice* device, const Lent& lent) {
    if (lent.isTexture)
        prGpuTextureRelease(device, lent.texture);
    else
        prGpuBufferRelease(device, lent.buffer);
}

// Makes a device texture or buffer for a resource of the frame, in the accesses of PrGpuAccessFlag_ShaderRead. Returns
// false if the device cannot make it.
bool makeLent(GpuGraph* g, const Resource& resource, Lent* out) {
    Lent made{.isTexture = resource.isTexture, .accesses = PrGpuAccessFlag_ShaderRead};
    if (resource.isTexture) {
        if (prGpuTextureCreate(g->device, &resource.textureDesc, &made.texture) != PrStatus_Ok)
            return false;
        made.textureDesc = resource.textureDesc;
        made.textureDesc.name = PrStringView{};
    } else {
        if (prGpuBufferCreate(g->device, &resource.bufferDesc, &made.buffer) != PrStatus_Ok)
            return false;
        made.bufferDesc = resource.bufferDesc;
        made.bufferDesc.name = PrStringView{};
    }
    *out = made;
    return true;
}

// Returns true if two ranges share a byte. A range's end saturates, so that the whole range overlaps every other.
bool overlaps(Range a, Range b) {
    uint64_t aEnd = a.size > UINT64_MAX - a.offset ? UINT64_MAX : a.offset + a.size;
    uint64_t bEnd = b.size > UINT64_MAX - b.offset ? UINT64_MAX : b.offset + b.size;
    return a.offset < bEnd && b.offset < aEnd;
}

bool writes(PrGpuAccessFlags accesses) {
    return (accesses & PrGpuAccessFlag_Write) != 0;
}

// Returns true if the accesses hold both a write and a read.
bool readsAndWrites(PrGpuAccessFlags accesses) {
    PrGpuAccessFlags notReads = PrGpuAccessFlag_Write | PrGpuAccessFlag_Discard;
    return writes(accesses) && (accesses & ~notReads) != 0;
}

// Returns a copy of `name` in the frame's memory.
PrStringView frameName(GpuGraph* g, PrStringView name) {
    if (name.size == 0)
        return PrStringView{};
    return PrStringView{g->frame.copy(name.data, uint32_t(name.size)), name.size};
}

// Returns the id of the frame's element at `index`. An id holds the frame's generation above the index, and is never
// zero.
uint32_t idOf(const GpuGraph* g, uint32_t index) {
    return uint32_t(g->generation) << 16 | (index + 1);
}

void report(GpuGraph* g, PrGpuGraphErrorKind kind, PassIndex pass) {
    PrGpuGraphError error{.kind = kind};
    if (pass != kNone) {
        error.pass = PrGpuGraphPass{idOf(g, pass)};
        error.name = g->passes.data[pass].name;
    }
    g->errors.push(error);
}

// Returns the index that `id` names among `count` elements of the frame, or none if it names none of them.
uint32_t indexOf(const GpuGraph* g, uint32_t id, uint32_t count) {
    uint32_t number = id & 0xffff;
    if (id >> 16 != g->generation || number == 0 || number > count)
        return kNone;
    return number - 1;
}

// Returns the pass that `id` names, or none, which it reports unless the id is zero.
PassIndex passOf(GpuGraph* g, PrGpuGraphPass pass) {
    PassIndex index = indexOf(g, pass.id, g->passes.count);
    if (index == kNone && pass.id != 0)
        report(g, PrGpuGraphErrorKind_StaleId, kNone);
    return index;
}

// Returns the kind of a resource.
ResourceKind kindOf(const Resource& resource) {
    if (resource.isTexture)
        return ResourceKind_Texture;
    return resource.isStructure ? ResourceKind_Structure : ResourceKind_Buffer;
}

// Returns the id of the caller's object that a resource holds.
uint32_t objectOf(const Resource& resource) {
    switch (kindOf(resource)) {
        case ResourceKind_Texture: return resource.texture.id;
        case ResourceKind_Structure: return resource.structure.id;
        default: return resource.buffer.id;
    }
}

// Returns the resource of `kind` that `id` names, or none, which it reports for `pass` unless the id is zero.
ResourceIndex resourceOf(GpuGraph* g, uint32_t id, ResourceKind kind, PassIndex pass) {
    ResourceIndex index = indexOf(g, id, g->resources.count);
    if (index != kNone && kindOf(g->resources.data[index]) != kind)
        index = kNone;
    if (index == kNone && id != 0)
        report(g, PrGpuGraphErrorKind_StaleId, pass);
    return index;
}

ResourceIndex addResource(GpuGraph* g, const Resource& resource) {
    PR_ASSERT(!g->isRecorded && g->resources.count < kPrGpuGraphMaxResources);
    g->resources.push(resource);
    return g->resources.count - 1;
}

// Returns the resource that an earlier import of the caller's object `id` of `kind` added to the frame, or kNone. Zero
// names no resource, so each import of it adds a resource of its own.
ResourceIndex importedResource(const GpuGraph* g, ResourceKind kind, uint32_t id) {
    if (id == 0)
        return kNone;
    for (ResourceIndex i = 0; i < g->resources.count; ++i) {
        const Resource& resource = g->resources.data[i];
        if (resource.isFrame || kindOf(resource) != kind)
            continue;
        if (objectOf(resource) == id)
            return i;
    }
    return kNone;
}

PassIndex addPass(GpuGraph* g, const Pass& pass) {
    PR_ASSERT(!g->isRecorded && g->passes.count < kPrGpuGraphMaxPasses);
    g->passes.push(pass);
    return g->passes.count - 1;
}

// Adds a pass's use of a resource, or adds the accesses to the use that the pass already has.
void addUse(GpuGraph* g, PassIndex pass, ResourceIndex resource, PrGpuAccessFlags accesses, Range range) {
    PR_ASSERT(!g->isRecorded && accesses != 0);
    if (pass == kNone || resource == kNone)
        return;
    Pass& p = g->passes.data[pass];
    for (UseIndex i = p.firstUse; i != kNone; i = g->uses.data[i].nextOfPass) {
        Use& use = g->uses.data[i];
        if (use.resource != resource)
            continue;
        bool reported = readsAndWrites(use.accesses);
        use.accesses |= accesses;
        use.range = kWholeRange;
        if (!reported && readsAndWrites(use.accesses))
            report(g, PrGpuGraphErrorKind_ReadWrite, pass);
        return;
    }
    if (readsAndWrites(accesses))
        report(g, PrGpuGraphErrorKind_ReadWrite, pass);
    g->uses.push(Use{
        .pass = pass,
        .resource = resource,
        .accesses = accesses,
        .range = range,
        .nextOfPass = kNone,
        .nextOfResource = kNone,
    });
    UseIndex added = g->uses.count - 1;
    if (p.lastUse == kNone)
        p.firstUse = added;
    else
        g->uses.data[p.lastUse].nextOfPass = added;
    p.lastUse = added;
}

// Declares that a pass writes an attachment and its resolve target. Clears an id that names no texture of the frame.
void addAttachment(GpuGraph* g, PassIndex pass, PrGpuGraphAttachment* attachment, PrGpuAccessFlags accesses) {
    PrGpuGraphTexture* const textures[] = {&attachment->texture, &attachment->resolve};
    for (PrGpuGraphTexture* texture : textures) {
        ResourceIndex resource = resourceOf(g, texture->id, true, pass);
        if (resource == kNone)
            *texture = PrGpuGraphTexture{};
        else
            addUse(g, pass, resource, accesses, kWholeRange);
    }
}

void addEdge(GpuGraph* g, PassIndex from, PassIndex to, bool keeps) {
    g->edges.push(Edge{.from = from, .to = to, .keeps = keeps, .nextFrom = kNone});
}

// Returns a pass's use of a resource, or null.
const Use* PR_NULLABLE useOf(const GpuGraph* g, PassIndex pass, ResourceIndex resource) {
    for (UseIndex i = g->passes.data[pass].firstUse; i != kNone; i = g->uses.data[i].nextOfPass) {
        if (g->uses.data[i].resource == resource)
            return &g->uses.data[i];
    }
    return nullptr;
}

// Links each resource's uses in the order that their passes were added, and adds the dependencies between the passes
// that use it. Of two uses that share bytes, the later added depends on the earlier if the earlier writes. If only the
// later writes, it follows the earlier, whose read must see the bytes as they were, but it does not need the earlier to
// be recorded.
void addDependencies(GpuGraph* g) {
    for (PassIndex pass = 0; pass < g->passes.count; ++pass) {
        for (UseIndex i = g->passes.data[pass].firstUse; i != kNone; i = g->uses.data[i].nextOfPass) {
            const Use& use = g->uses.data[i];
            Resource& resource = g->resources.data[use.resource];
            for (UseIndex e = resource.firstUse; e != kNone; e = g->uses.data[e].nextOfResource) {
                const Use& earlier = g->uses.data[e];
                if (!overlaps(earlier.range, use.range))
                    continue;
                if (writes(earlier.accesses))
                    addEdge(g, earlier.pass, pass, true);
                else if (writes(use.accesses))
                    addEdge(g, earlier.pass, pass, false);
            }
            if (resource.lastUse == kNone)
                resource.firstUse = i;
            else
                g->uses.data[resource.lastUse].nextOfResource = i;
            resource.lastUse = i;
        }
    }
    for (EdgeIndex i = 0; i < g->edges.count; ++i) {
        Edge& edge = g->edges.data[i];
        edge.nextFrom = g->passes.data[edge.from].firstEdge;
        g->passes.data[edge.from].firstEdge = i;
    }
}

// Marks the passes that a result of the frame depends on: a pass that declares no write, a pass that writes a resource
// that is left, and every pass that such a pass depends on. Counts each resource's recorded passes.
void markRecorded(GpuGraph* g) {
    for (PassIndex pass = 0; pass < g->passes.count; ++pass) {
        Pass& p = g->passes.data[pass];
        bool hasWrite = false;
        bool writesResult = false;
        for (UseIndex i = p.firstUse; i != kNone; i = g->uses.data[i].nextOfPass) {
            const Use& use = g->uses.data[i];
            if (!writes(use.accesses))
                continue;
            hasWrite = true;
            writesResult = writesResult || g->resources.data[use.resource].isLeft;
        }
        p.isRecorded = writesResult || !hasWrite;
    }
    // Most edges run from an earlier added pass to a later one, so a sweep from the last edge marks most passes at
    // once.
    for (bool changed = true; changed;) {
        changed = false;
        for (EdgeIndex i = g->edges.count; i-- > 0;) {
            const Edge& edge = g->edges.data[i];
            if (!edge.keeps || !g->passes.data[edge.to].isRecorded || g->passes.data[edge.from].isRecorded)
                continue;
            g->passes.data[edge.from].isRecorded = true;
            changed = true;
        }
    }
    for (const Use& use : g->uses.span()) {
        if (g->passes.data[use.pass].isRecorded)
            ++g->resources.data[use.resource].users;
    }
}

// Returns the accesses that a barrier brings a resource to for `first`, a use by the pass at `position` of the walk's
// order. A write goes to its own accesses. A read goes to the accesses of every read by the passes that follow, up to
// the next write, so that one barrier serves them all.
PrGpuAccessFlags accessesFor(const Walk* w, uint32_t position, const Use& first) {
    PrGpuAccessFlags accesses = first.accesses;
    if (writes(accesses))
        return accesses;
    for (uint32_t i = position + 1; i < w->count; ++i) {
        const Use* use = useOf(w->graph, w->order[i], first.resource);
        if (use == nullptr)
            continue;
        if (writes(use->accesses))
            break;
        accesses |= use->accesses;
    }
    return accesses;
}

void walkBegin(Walk* w) {
    GpuGraph* g = w->graph;
    g->written.clear();
    w->stats = PrGpuGraphStats{};
    for (ResourceIndex i = 0; i < g->resources.count; ++i) {
        const Resource& resource = g->resources.data[i];
        bool isAbsent = !resource.isFrame && objectOf(resource) == 0;
        w->states[i] = ResourceState{
            .accesses = resource.accesses,
            .written = kNone,
            .remaining = resource.users,
            .lent = kNone,
            .isAbsent = isAbsent,
        };
    }
}

// Gives a resource of the frame its device texture or buffer, for its first use, by the pass at `position`: a free one
// as the graph's priority says, or a new one.
void lend(Walk* w, uint32_t position, const Use& use) {
    GpuGraph* g = w->graph;
    Resource& resource = g->resources.data[use.resource];
    ResourceState& state = w->states[use.resource];
    PrGpuAccessFlags accesses = accessesFor(w, position, use);
    LentIndex found = kNone;
    LentIndex other = kNone;
    for (LentIndex i = 0; i < g->lent.count; ++i) {
        const Lent& lent = g->lent.data[i];
        if (lent.isHeld || !fits(lent, resource))
            continue;
        if (lent.accesses == accesses) {
            found = i;
            break;
        }
        // A graph that favors barriers leaves a device resource in accesses that write for a first use in those
        // accesses. One in accesses that only read matches no first use, and costs the barrier that a new one costs.
        if (other == kNone && (g->priority == PrGpuGraphPriority_Memory || !writes(lent.accesses)))
            other = i;
    }
    if (found == kNone)
        found = other;
    if (found == kNone) {
        Lent made{};
        if (!makeLent(g, resource, &made)) {
            state.isAbsent = true;
            return;
        }
        g->lent.push(made);
        found = g->lent.count - 1;
    }
    Lent& lent = g->lent.data[found];
    if (!lent.isUsed && lent.isTexture) {
        ++w->stats.textures;
        w->stats.textureBytes += resource.bytes;
    } else if (!lent.isUsed) {
        ++w->stats.buffers;
        w->stats.bufferBytes += resource.bytes;
    }
    lent.isHeld = true;
    lent.isUsed = true;
    resource.texture = lent.texture;
    resource.buffer = lent.buffer;
    state.lent = found;
    state.accesses = lent.accesses;
    state.isFresh = true;
}

// Takes back the device texture or buffer of a resource of the frame after its last use, in the accesses of that use.
void takeBack(Walk* w, ResourceIndex index) {
    GpuGraph* g = w->graph;
    Resource& resource = g->resources.data[index];
    ResourceState& state = w->states[index];
    resource.texture = PrGpuTexture{};
    resource.buffer = PrGpuBuffer{};
    if (state.lent == kNone)
        return;
    g->lent.data[state.lent].isHeld = false;
    g->lent.data[state.lent].accesses = state.accesses;
    state.lent = kNone;
}

// Makes the times of a frame of at most `capacity` passes, whose names take `nameBytes`.
FrameTimes* timesCreate(TimingSink* sink, uint32_t capacity, uint32_t nameBytes) {
    size_t timesBytes = sizeof(PrGpuGraphPassTime) * capacity;
    uint8_t* block = static_cast<uint8_t*>(prMemoryAlloc(sizeof(FrameTimes) + timesBytes + nameBytes));
    FrameTimes* times = reinterpret_cast<FrameTimes*>(block);
    *times = FrameTimes{
        .sink = sink,
        .capacity = capacity,
        .times = reinterpret_cast<PrGpuGraphPassTime*>(block + sizeof(FrameTimes)),
        .names = reinterpret_cast<char*>(block + sizeof(FrameTimes) + timesBytes),
    };
    return times;
}

// Adds a pass to the times of a frame, with its name.
void timesAdd(FrameTimes* times, PrStringView name) {
    PR_ASSERT(times->count < times->capacity);
    char* bytes = times->names + times->nameBytes;
    prMemCopy(bytes, name.data, name.size);
    times->nameBytes += uint32_t(name.size);
    times->times[times->count++] = PrGpuGraphPassTime{.name = PrStringView{bytes, name.size}};
}

void sinkRelease(TimingSink* sink) {
    if (sink->references.fetchSub(1) != 1)
        return;
    prMemoryFree(sink->pending);
    prMutexReset(&sink->mutex);
    prMemoryFree(sink);
}

// Takes the times of a frame's spans, on the device's thread, and leaves them in the sink.
void timesDone(void* PR_NULLABLE context, const PrGpuSpanTime* PR_NULLABLE spans, uint32_t count) {
    FrameTimes* times = static_cast<FrameTimes*>(context);
    TimingSink* sink = times->sink;
    if (spans == nullptr) {
        prMemoryFree(times);
        sinkRelease(sink);
        return;
    }
    for (uint32_t i = 0; i < times->count; ++i) {
        PrGpuSpanTime span = i < count ? spans[i] : PrGpuSpanTime{};
        times->times[i].milliseconds = span.busy * 1e3;
        times->times[i].spanMilliseconds = (span.end - span.begin) * 1e3;
        times->times[i].startMilliseconds = span.begin * 1e3;
    }
    prMutexLock(&sink->mutex);
    FrameTimes* replaced = sink->pending;
    sink->pending = times;
    ++sink->doneFrames;
    prMutexUnlock(&sink->mutex);
    prMemoryFree(replaced);
    sinkRelease(sink);
}

// Returns true if a use needs a barrier on a resource in `state`.
bool useNeedsBarrier(const GpuGraph* g, const ResourceState& state, const Use& use) {
    // A read needs no barrier if an earlier barrier went to its accesses.
    if (!writes(use.accesses) && !writes(state.accesses) && (state.accesses & use.accesses) == use.accesses)
        return false;
    if (use.accesses != state.accesses)
        return true;
    // Passes run in the order of their recording, so two passes that use a texture only as an attachment need no
    // barrier between them.
    if ((use.accesses | PrGpuAccessFlag_Attachment) == PrGpuAccessFlag_Attachment)
        return false;
    // A write in the accesses of the writes before it waits for them only if it shares bytes with one of them.
    for (WrittenIndex i = state.written; i != kNone; i = g->written.data[i].next) {
        if (overlaps(g->written.data[i].range, use.range))
            return true;
    }
    return false;
}

// Records a barrier that brings a resource to `after`.
void walkBarrier(Walk* w, ResourceIndex index, PrGpuAccessFlags after) {
    const Resource& resource = w->graph->resources.data[index];
    ResourceState& state = w->states[index];
    ++w->stats.barriers;
    if (resource.isTexture) {
        // The first barrier of a texture of the frame need not keep what its device texture held.
        PrGpuAccessFlags before = state.accesses;
        if (state.isFresh)
            before |= PrGpuAccessFlag_Discard;
        prGpuCommandsTextureBarrier(w->commands, resource.texture, PrGpuSubresources{}, before, after);
    } else if (resource.isStructure) {
        // No API has a barrier of one structure that is finer than a barrier of memory.
        prGpuCommandsGlobalBarrier(w->commands, state.accesses, after);
    } else {
        prGpuCommandsBufferBarrier(w->commands, resource.buffer, state.accesses, after);
    }
    state.written = kNone;
    state.isFresh = false;
    state.accesses = after;
}

// Brings a resource to the accesses of a use by the pass at `position`.
void walkUse(Walk* w, uint32_t position, const Use& use) {
    GpuGraph* g = w->graph;
    ResourceState& state = w->states[use.resource];
    bool isWrite = writes(use.accesses);
    if (!isWrite && !state.isWritten && g->resources.data[use.resource].isFrame)
        report(g, PrGpuGraphErrorKind_UnwrittenRead, use.pass);
    state.isWritten = state.isWritten || isWrite;
    if (useNeedsBarrier(g, state, use))
        walkBarrier(w, use.resource, accessesFor(w, position, use));
    if (isWrite) {
        g->written.push(Written{use.range, state.written});
        state.written = g->written.count - 1;
    }
}

// Returns the texture that a texture of the graph has on the device now, or zero.
PrGpuTexture textureOf(const GpuGraph* g, PrGpuGraphTexture texture) {
    ResourceIndex index = indexOf(g, texture.id, g->resources.count);
    if (index == kNone || !g->resources.data[index].isTexture)
        return PrGpuTexture{};
    return g->resources.data[index].texture;
}

PrGpuAttachment attachmentOf(const GpuGraph* g, const PrGpuGraphAttachment& attachment) {
    return PrGpuAttachment{
        .texture = textureOf(g, attachment.texture),
        .resolve = textureOf(g, attachment.resolve),
        .level = attachment.level,
        .layer = attachment.layer,
        .load = attachment.load,
        .store = attachment.store,
    };
}

// Returns true if an attachment has the textures that a pass needs of it.
bool isComplete(const PrGpuAttachment& attachment) {
    bool resolves = attachment.store == PrGpuStore_Resolve || attachment.store == PrGpuStore_ResolveKeep;
    return attachment.texture.id != 0 && (!resolves || attachment.resolve.id != 0);
}

// Writes the device's description of a pass that draws to `out`. Returns false if the pass has no attachment, or lacks
// a texture of one.
bool passDesc(const GpuGraph* g, const Pass& pass, PrGpuPassDesc* out) {
    PrGpuPassDesc desc{
        .viewCount = pass.desc.viewCount,
        .colorCount = pass.desc.colorCount,
        .depthStencil = attachmentOf(g, pass.desc.depthStencil),
        .stencilLoad = pass.desc.stencilLoad,
        .stencilStore = pass.desc.stencilStore,
        .clearDepth = pass.desc.clearDepth,
        .clearStencil = pass.desc.clearStencil,
        .name = pass.name,
    };
    bool hasDepthStencil = pass.desc.depthStencil.texture.id != 0;
    bool complete = (desc.colorCount != 0 || hasDepthStencil) && (!hasDepthStencil || isComplete(desc.depthStencil));
    for (uint32_t i = 0; i < desc.colorCount; ++i) {
        desc.color[i] = attachmentOf(g, pass.desc.color[i]);
        desc.clearColor[i] = pass.desc.clearColor[i];
        complete = complete && isComplete(desc.color[i]);
    }
    *out = desc;
    return complete;
}

// Walks the pass at `position` of the order: lends to the resources of the frame that it is the first to use, brings
// its resources to its accesses, records it, and takes back from the resources that it is the last to use. A pass that
// uses a resource without a device texture or buffer changes nothing and is not recorded.
void walkPass(Walk* w, uint32_t position) {
    GpuGraph* g = w->graph;
    const Pass& pass = g->passes.data[w->order[position]];
    bool isPresent = true;
    for (UseIndex i = pass.firstUse; i != kNone; i = g->uses.data[i].nextOfPass) {
        const Use& use = g->uses.data[i];
        ResourceState& state = w->states[use.resource];
        if (g->resources.data[use.resource].isFrame && !state.isBegun) {
            state.isBegun = true;
            lend(w, position, use);
        }
        isPresent = isPresent && !state.isAbsent;
    }
    PrGpuPassDesc desc{};
    if (pass.draws)
        isPresent = isPresent && passDesc(g, pass, &desc);
    if (isPresent) {
        for (UseIndex i = pass.firstUse; i != kNone; i = g->uses.data[i].nextOfPass)
            walkUse(w, position, g->uses.data[i]);
        ++w->stats.passes;
    }
    bool timed = isPresent && w->times != nullptr;
    if (timed) {
        timesAdd(w->times, pass.name);
        prGpuCommandsBeginSpan(w->commands);
    }
    if (isPresent && pass.draws) {
        PrGpuPass* encoder = prGpuPassBegin(w->commands, &desc);
        pass.draw(pass.context, encoder);
        prGpuPassEnd(encoder);
    } else if (isPresent) {
        prGpuCommandsPushGroup(w->commands, pass.name);
        pass.record(pass.context, w->commands);
        prGpuCommandsPopGroup(w->commands);
    }
    if (timed)
        prGpuCommandsEndSpan(w->commands);
    for (UseIndex i = pass.firstUse; i != kNone; i = g->uses.data[i].nextOfPass) {
        ResourceIndex index = g->uses.data[i].resource;
        if (--w->states[index].remaining == 0 && g->resources.data[index].isFrame)
            takeBack(w, index);
    }
}

// Ends a walk: brings each result of the frame to the accesses that the graph leaves it in.
void walkEnd(Walk* w) {
    GpuGraph* g = w->graph;
    for (ResourceIndex i = 0; i < g->resources.count; ++i) {
        const Resource& resource = g->resources.data[i];
        const ResourceState& state = w->states[i];
        if (resource.isLeft && !state.isAbsent && state.accesses != resource.left)
            walkBarrier(w, i, resource.left);
    }
}

// Fills `order` with the recorded passes: the order that they were added in, changed only where a pass depends on a
// pass that was added after it. Each pass placed is the earliest added whose dependencies are all placed. If every
// unplaced pass depends on another, the dependencies have a cycle. The earliest added of them is then reported and
// placed ahead of the passes that it depends on.
void orderPasses(GpuGraph* g, PassIndex* order, uint32_t count) {
    uint32_t* unmet = g->frame.alloc<uint32_t>(g->passes.count);    // by pass, its dependencies still to be placed
    bool* isPlaced = g->frame.alloc<bool>(g->passes.count);         // by pass
    uint32_t at = 0;
    for (PassIndex pass = 0; pass < g->passes.count; ++pass) {
        unmet[pass] = 0;
        isPlaced[pass] = false;
        if (g->passes.data[pass].isRecorded)
            order[at++] = pass;
    }
    for (const Edge& edge : g->edges.span()) {
        if (g->passes.data[edge.from].isRecorded && g->passes.data[edge.to].isRecorded)
            ++unmet[edge.to];
    }
    for (uint32_t position = 0; position < count; ++position) {
        uint32_t next = position;
        while (next < count && unmet[order[next]] != 0)
            ++next;
        if (next == count) {
            next = position;
            report(g, PrGpuGraphErrorKind_Cycle, order[next]);
        }
        // The passes that are still to be placed stay in the order that they were added.
        PassIndex pass = order[next];
        prMemMove(order + position + 1, order + position, size_t(next - position) * sizeof(PassIndex));
        order[position] = pass;
        isPlaced[pass] = true;
        for (EdgeIndex i = g->passes.data[pass].firstEdge; i != kNone; i = g->edges.data[i].nextFrom) {
            const Edge& edge = g->edges.data[i];
            if (g->passes.data[edge.to].isRecorded && !isPlaced[edge.to])
                --unmet[edge.to];
        }
    }
}

// Drops the graph's references to the resources that the frame imported.
void releaseImports(GpuGraph* graph) {
    for (const Resource& resource : graph->resources.span()) {
        if (resource.isFrame)
            continue;
        if (resource.isTexture)
            prGpuTextureRelease(graph->device, resource.texture);
        else if (resource.isStructure)
            prGpuStructureRelease(graph->device, resource.structure);
        else
            prGpuBufferRelease(graph->device, resource.buffer);
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrGpuGraph : GpuGraph {};

PrGpuGraphOptions prGpuGraphOptionsDefault(void) {
    return PrGpuGraphOptions{.priority = PrGpuGraphPriority_Barriers};
}

PrGpuGraph* prGpuGraphCreate(PrGpuDevice* device, const PrGpuGraphOptions* PR_NULLABLE options) {
    PrGpuGraph* graph = allocZeroed<PrGpuGraph>();
    graph->device = device;
    graph->frame.firstPage = 16 * 1024;
    graph->frame.largestPage = 256 * 1024;
    graph->priority = options != nullptr ? options->priority : prGpuGraphOptionsDefault().priority;
    return graph;
}

void prGpuGraphDestroy(PrGpuGraph* PR_NULLABLE graph) {
    if (graph == nullptr)
        return;
    if (!graph->isRecorded)
        releaseImports(graph);
    for (const Lent& lent : graph->lent.span())
        releaseLent(graph->device, lent);
    graph->resources.reset();
    graph->passes.reset();
    graph->uses.reset();
    graph->edges.reset();
    graph->errors.reset();
    graph->written.reset();
    graph->lent.reset();
    graph->frame.reset();
    prMemoryFree(graph->latest);
    if (graph->sink != nullptr)
        sinkRelease(graph->sink);
    prMemoryFree(graph);
}

void prGpuGraphBegin(PrGpuGraph* graph) {
    ++graph->generation;
    if (graph->sink != nullptr) {
        TimingSink* sink = graph->sink;
        prMutexLock(&sink->mutex);
        FrameTimes* pending = sink->pending;
        sink->pending = nullptr;
        graph->timedFrames = sink->doneFrames;
        prMutexUnlock(&sink->mutex);
        if (pending != nullptr) {
            prMemoryFree(graph->latest);
            graph->latest = pending;
        }
    }
    if (!graph->isRecorded)
        releaseImports(graph);
    graph->isRecorded = false;
    graph->resources.clear();
    graph->passes.clear();
    graph->uses.clear();
    graph->edges.clear();
    graph->errors.clear();
    graph->written.clear();
    graph->frame.clear();
    for (LentIndex i = graph->lent.count; i-- > 0;) {
        Lent& lent = graph->lent.data[i];
        lent.idleFrames = lent.isUsed ? 0 : lent.idleFrames + 1;
        lent.isHeld = false;
        lent.isUsed = false;
        if (lent.idleFrames > kIdleFrames) {
            releaseLent(graph->device, lent);
            graph->lent.erase(i);
        }
    }
}

void* prGpuGraphAlloc(PrGpuGraph* graph, size_t size) {
    return graph->frame.allocBytes(size, kAllocAlignment);
}

PrGpuGraphTexture prGpuGraphImportTexture(PrGpuGraph* graph, PrGpuTexture texture, PrGpuAccessFlags accesses) {
    ResourceIndex imported = importedResource(graph, ResourceKind_Texture, texture.id);
    if (imported != kNone)
        return PrGpuGraphTexture{idOf(graph, imported)};
    prGpuTextureRetain(graph->device, texture);
    ResourceIndex index = addResource(graph, Resource{
        .isTexture = true,
        .texture = texture,
        .accesses = accesses,
        .firstUse = kNone,
        .lastUse = kNone,
    });
    return PrGpuGraphTexture{idOf(graph, index)};
}

PrGpuGraphBuffer prGpuGraphImportBuffer(PrGpuGraph* graph, PrGpuBuffer buffer, PrGpuAccessFlags accesses) {
    ResourceIndex imported = importedResource(graph, ResourceKind_Buffer, buffer.id);
    if (imported != kNone)
        return PrGpuGraphBuffer{idOf(graph, imported)};
    prGpuBufferRetain(graph->device, buffer);
    ResourceIndex index = addResource(graph, Resource{
        .buffer = buffer,
        .accesses = accesses,
        .firstUse = kNone,
        .lastUse = kNone,
    });
    return PrGpuGraphBuffer{idOf(graph, index)};
}

void prGpuGraphLeaveTexture(PrGpuGraph* graph, PrGpuGraphTexture texture, PrGpuAccessFlags accesses) {
    PR_ASSERT(!graph->isRecorded);
    ResourceIndex index = resourceOf(graph, texture.id, ResourceKind_Texture, kNone);
    if (index == kNone)
        return;
    Resource& resource = graph->resources.data[index];
    PR_ASSERT(!resource.isFrame);
    // A texture of the frame has no device texture once its passes are recorded, so it cannot be left in accesses.
    if (resource.isFrame)
        return;
    resource.isLeft = true;
    resource.left = accesses;
}

void prGpuGraphLeaveBuffer(PrGpuGraph* graph, PrGpuGraphBuffer buffer, PrGpuAccessFlags accesses) {
    PR_ASSERT(!graph->isRecorded);
    ResourceIndex index = resourceOf(graph, buffer.id, ResourceKind_Buffer, kNone);
    if (index == kNone)
        return;
    Resource& resource = graph->resources.data[index];
    PR_ASSERT(!resource.isFrame);
    // A buffer of the frame has no device buffer once its passes are recorded, so it cannot be left in accesses.
    if (resource.isFrame)
        return;
    resource.isLeft = true;
    resource.left = accesses;
}

PrGpuGraphTexture prGpuGraphAddTexture(PrGpuGraph* graph, const PrGpuTextureDesc* desc) {
    Resource resource{
        .isTexture = true,
        .isFrame = true,
        .textureDesc = *desc,
        .bytes = textureBytes(*desc),
        .firstUse = kNone,
        .lastUse = kNone,
    };
    resource.textureDesc.name = frameName(graph, desc->name);
    return PrGpuGraphTexture{idOf(graph, addResource(graph, resource))};
}

PrGpuGraphBuffer prGpuGraphAddBuffer(PrGpuGraph* graph, const PrGpuBufferDesc* desc) {
    Resource resource{.isFrame = true, .bufferDesc = *desc, .bytes = desc->size, .firstUse = kNone, .lastUse = kNone};
    resource.bufferDesc.name = frameName(graph, desc->name);
    return PrGpuGraphBuffer{idOf(graph, addResource(graph, resource))};
}

PrGpuTexture prGpuGraphTexture(const PrGpuGraph* graph, PrGpuGraphTexture texture) {
    return textureOf(graph, texture);
}

PrGpuBuffer prGpuGraphBuffer(const PrGpuGraph* graph, PrGpuGraphBuffer buffer) {
    ResourceIndex index = indexOf(graph, buffer.id, graph->resources.count);
    if (index == kNone || kindOf(graph->resources.data[index]) != ResourceKind_Buffer)
        return PrGpuBuffer{};
    return graph->resources.data[index].buffer;
}

PrGpuGraphStructure prGpuGraphImportStructure(PrGpuGraph* graph, PrGpuStructure structure, PrGpuAccessFlags accesses) {
    ResourceIndex imported = importedResource(graph, ResourceKind_Structure, structure.id);
    if (imported != kNone)
        return PrGpuGraphStructure{idOf(graph, imported)};
    prGpuStructureRetain(graph->device, structure);
    ResourceIndex index = addResource(graph, Resource{
        .isStructure = true,
        .structure = structure,
        .accesses = accesses,
        .firstUse = kNone,
        .lastUse = kNone,
    });
    return PrGpuGraphStructure{idOf(graph, index)};
}

void prGpuGraphLeaveStructure(PrGpuGraph* graph, PrGpuGraphStructure structure, PrGpuAccessFlags accesses) {
    PR_ASSERT(!graph->isRecorded);
    ResourceIndex index = resourceOf(graph, structure.id, ResourceKind_Structure, kNone);
    if (index == kNone)
        return;
    graph->resources.data[index].isLeft = true;
    graph->resources.data[index].left = accesses;
}

void prGpuGraphUseStructure(PrGpuGraph* graph, PrGpuGraphPass pass, PrGpuGraphStructure structure,
        PrGpuAccessFlags accesses) {
    PassIndex index = passOf(graph, pass);
    addUse(graph, index, resourceOf(graph, structure.id, ResourceKind_Structure, index), accesses, kWholeRange);
}

PrGpuStructure prGpuGraphStructure(const PrGpuGraph* graph, PrGpuGraphStructure structure) {
    ResourceIndex index = indexOf(graph, structure.id, graph->resources.count);
    if (index == kNone || kindOf(graph->resources.data[index]) != ResourceKind_Structure)
        return PrGpuStructure{};
    return graph->resources.data[index].structure;
}

PrGpuGraphPassDesc prGpuGraphPassDescColor(PrGpuGraphTexture texture, PrGpuLoad load, PrColor clear) {
    PrGpuGraphPassDesc desc{};
    desc.viewCount = 1;
    desc.colorCount = 1;
    desc.color[0] = PrGpuGraphAttachment{.texture = texture, .load = load, .store = PrGpuStore_Keep};
    desc.clearColor[0] = clear;
    return desc;
}

PrGpuGraphPass prGpuGraphAddPass(PrGpuGraph* graph, const PrGpuGraphPassDesc* desc, PrGpuGraphDrawFn draw,
        void* PR_NULLABLE context) {
    PR_ASSERT(desc->colorCount <= kPrGpuMaxColorAttachments);
    PassIndex index = addPass(graph, Pass{
        .draws = true,
        .desc = *desc,
        .draw = draw,
        .context = context,
        .firstUse = kNone,
        .lastUse = kNone,
        .firstEdge = kNone,
    });
    PrStringView name = frameName(graph, desc->name);
    Pass& pass = graph->passes.data[index];
    pass.name = name;
    pass.desc.name = name;
    for (uint32_t i = 0; i < desc->colorCount; ++i)
        addAttachment(graph, index, &pass.desc.color[i], PrGpuAccessFlag_ColorAttachment);
    addAttachment(graph, index, &pass.desc.depthStencil, PrGpuAccessFlag_DepthStencilWrite);
    return PrGpuGraphPass{idOf(graph, index)};
}

PrGpuGraphPass prGpuGraphAddWork(PrGpuGraph* graph, PrStringView name, PrGpuGraphRecordFn record, void* PR_NULLABLE context) {
    PassIndex index = addPass(graph, Pass{
        .record = record,
        .context = context,
        .firstUse = kNone,
        .lastUse = kNone,
        .firstEdge = kNone,
    });
    PrStringView copied = frameName(graph, name);
    graph->passes.data[index].name = copied;
    return PrGpuGraphPass{idOf(graph, index)};
}

void prGpuGraphUseTexture(PrGpuGraph* graph, PrGpuGraphPass pass, PrGpuGraphTexture texture, PrGpuAccessFlags accesses) {
    PassIndex index = passOf(graph, pass);
    addUse(graph, index, resourceOf(graph, texture.id, ResourceKind_Texture, index), accesses, kWholeRange);
}

void prGpuGraphUseBuffer(PrGpuGraph* graph, PrGpuGraphPass pass, PrGpuGraphBuffer buffer, PrGpuAccessFlags accesses) {
    PassIndex index = passOf(graph, pass);
    addUse(graph, index, resourceOf(graph, buffer.id, ResourceKind_Buffer, index), accesses, kWholeRange);
}

void prGpuGraphUseBufferRange(PrGpuGraph* graph, PrGpuGraphPass pass, PrGpuGraphBuffer buffer,
        PrGpuAccessFlags accesses, uint64_t offset, uint64_t size) {
    PassIndex index = passOf(graph, pass);
    addUse(graph, index, resourceOf(graph, buffer.id, ResourceKind_Buffer, index), accesses, Range{offset, size});
}

void prGpuGraphFollowPass(PrGpuGraph* graph, PrGpuGraphPass pass, PrGpuGraphPass earlier) {
    PR_ASSERT(!graph->isRecorded);
    PassIndex to = passOf(graph, pass);
    PassIndex from = passOf(graph, earlier);
    if (to != kNone && from != kNone)
        addEdge(graph, from, to, true);
}

PrGpuGraphStats prGpuGraphRecord(PrGpuGraph* graph, PrGpuCommands* commands) {
    PR_ASSERT(!graph->isRecorded);
    graph->isRecorded = true;
    addDependencies(graph);
    markRecorded(graph);

    uint32_t count = 0;
    for (const Pass& pass : graph->passes.span())
        count += pass.isRecorded ? 1 : 0;
    PassIndex* order = graph->frame.alloc<PassIndex>(count);
    orderPasses(graph, order, count);

    Walk walk{
        .graph = graph,
        .commands = commands,
        .order = order,
        .count = count,
        .states = graph->frame.alloc<ResourceState>(graph->resources.count),
    };
    PrGpuDeviceInfo info = prGpuDeviceInfo(graph->device);
    if (graph->timing == PrGpuGraphTiming_Passes && (info.features & PrGpuFeatureFlag_SpanTimestamps) != 0 && count != 0) {
        if (graph->sink == nullptr) {
            graph->sink = allocZeroed<TimingSink>();
            graph->sink->references.store(1);
            prMutexInit(&graph->sink->mutex);
        }
        uint32_t nameBytes = 0;
        for (uint32_t i = 0; i < count; ++i)
            nameBytes += uint32_t(graph->passes.data[order[i]].name.size);
        walk.times = timesCreate(graph->sink, count, nameBytes);
        graph->sink->references.fetchAdd(1);
        prGpuCommandsOnSpans(commands, timesDone, walk.times);
    }
    walkBegin(&walk);
    for (uint32_t position = 0; position < count; ++position)
        walkPass(&walk, position);
    walkEnd(&walk);
    releaseImports(graph);
    return walk.stats;
}

void prGpuGraphSetTiming(PrGpuGraph* graph, PrGpuGraphTiming timing) {
    graph->timing = timing;
}

uint64_t prGpuGraphTimedFrames(const PrGpuGraph* graph) {
    return graph->timedFrames;
}

uint32_t prGpuGraphPassTimes(const PrGpuGraph* graph, PrGpuGraphPassTime* PR_NULLABLE out, uint32_t capacity) {
    if (graph->latest == nullptr)
        return 0;
    const FrameTimes& times = *graph->latest;
    for (uint32_t i = 0; i < times.count && i < capacity; ++i)
        out[i] = times.times[i];
    return times.count;
}

uint32_t prGpuGraphErrorCount(const PrGpuGraph* graph) {
    return graph->errors.count;
}

PrGpuGraphError prGpuGraphError(const PrGpuGraph* graph, uint32_t index) {
    PR_ASSERT(index < graph->errors.count);
    return graph->errors.data[index];
}
