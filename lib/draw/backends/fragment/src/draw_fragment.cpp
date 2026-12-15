// The fragment draw backend, which turns a list into instances whose coverage, clips and paint a fragment shader
// evaluates.
//
// A build walks the part of the list, adding the frame's records to its storage (draw_fragment_walk.h), and then orders
// the passes and the instances of the finished frame (draw_fragment_finish.h). The renderer's state on its device
// (draw_fragment_device.h) prepares and renders each frame that a build makes.

#include "pr/draw_fragment.h"
#include "draw/backends/fragment/src/draw_fragment.h"

#include "pr/alloc.h"
#include "pr/draw_glyph.h"
#include "pr/draw_renderer_backend.h"
#include "pr/draw_shared_atlas.h"
#include "pr/path.h"
#include "pr/path_polyline.h"
#include "pr/path_sparse.h"
#include "pr/path_tessellator.h"
#include "pr/raw_array.h"
#include "pr/rect_pack.h"

#include "draw/backends/fragment/src/draw_fragment_device.h"
#include "draw/backends/fragment/src/draw_fragment_finish.h"
#include "draw/backends/fragment/src/draw_fragment_kept.h"
#include "draw/backends/fragment/src/draw_fragment_walk.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Builds

// Adds the requests for the atlas's pages.
void finishRequests(FragmentWalk& w) {
    Fragment* f = w.f;
    uint32_t size = w.f->atlasSize;
    for (uint32_t page = 0; page < prDrawAtlasPageCount(f->atlas); ++page) {
        uint32_t texture = fragmentPageTexture(w, page);
        PrIRect region{};
        bool changed = prDrawAtlasTakeChanges(f->atlas, page, &region);
        bool create = page >= f->pagesCreated;
        if (create)
            region = PrIRect{0, 0, int32_t(size), int32_t(size)};
        else if (!changed)
            continue;
        uint32_t left = uint32_t(region.left);
        uint32_t top = uint32_t(region.top);
        PrPixelView pageTexels = prDrawAtlasPageTexels(f->atlas, page);
        const uint8_t* texels = pageTexels.data + size_t(top) * pageTexels.stride + left;
        FragmentTextureOp op = create ? FragmentTextureOp_Create : FragmentTextureOp_Update;
        w.b->requests.push(FragmentTextureRequest{
            .op = op,
            .format = PrPixelFormat_R8,
            .texture = texture,
            .origin = {left, top},
            .texels = PrPixelView{texels, pageTexels.stride, {prIRectWidth(region), prIRectHeight(region)}},
        });
    }
    f->pagesCreated = prDrawAtlasPageCount(f->atlas);
}

void describe(const FragmentFrameStorage* b, uint32_t width, uint32_t height, FragmentFrame* out) {
    *out = FragmentFrame{};
    out->extent.x = width;
    out->extent.y = height;
    out->requests = b->requests.data;
    out->requestCount = b->requests.count;
    out->textures = b->textures.data;
    out->textureCount = b->textures.count;
    out->hostTextures = b->hostTextures.data;
    out->hostTextureCount = b->hostTextures.count;
    out->ycbcrs = b->ycbcrs.data;
    out->ycbcrCount = b->ycbcrs.count;
    out->planes = b->planes.data;
    out->planeCount = b->planes.count;
    out->rampTables = b->rampTables.data;
    out->rampCells = b->rampCells.data;
    out->rampCount = b->rampTables.count / (kFragmentRampResolution + 1);
    out->rampPieces = b->rampPieces.data;
    out->rampPieceCount = b->rampPieces.count;
    out->rampColors = b->rampColors.data;
    out->rampColorCount = b->rampColors.count;
    out->instances = b->instances.data;
    out->instanceCount = b->instances.count;
    out->values = b->values.data;
    out->valueCount = b->values.count;
    out->coverage = b->coverage.data;
    out->coverageCount = b->coverage.count;
    out->tileData = b->tileData.data;
    out->tileDataCount = b->tileData.count;
    out->paints = b->paints.data;
    out->paintCount = b->paints.count;
    out->clips = b->clips.data;
    out->clipCount = b->clips.count;
    out->clipShapes = b->clipShapes.data;
    out->clipShapeCount = b->clipShapes.count;
    out->shapes = b->shapes.data;
    out->shapeCount = b->shapes.count;
    out->pieces = b->pieces.data;
    out->pieceCount = b->pieces.count;
    out->maps = b->maps.data;
    out->mapCount = b->maps.count;
    out->mapData = b->mapData.data;
    out->mapDataCount = b->mapData.count;
    out->mapIndices = b->mapIndices.data;
    out->mapIndexCount = b->mapIndices.count;
    out->filters = b->filters.data;
    out->filterCount = b->filters.count;
    out->filterData = b->filterData.data;
    out->filterDataCount = b->filterData.count;
    out->layers = b->layers.data;
    out->layerCount = b->layers.count;
    out->atlases = b->atlases.data;
    out->atlasCount = b->atlases.count;
    out->passes = b->passes.data;
    out->passCount = b->passes.count;
    out->beneath = b->beneath;
    out->listSplits = b->listSplits;
    out->releases = b->releases.data;
    out->releaseCount = b->releases.count;
}

// ---------------------------------------------------------------------------------------------------------------------
// Building frames

// Creates the state that builds share, for the options.
Fragment* fragmentCreate(const PrDrawFragmentOptions& o) {
    Fragment* f = allocZeroed<Fragment>();
    f->targetReads = true;
    f->border = true;
    PrRectPackDesc boxes = prRectPackDescDefault(PrUVec2{kFragmentAtlasSize, kFragmentAtlasSize});
    boxes.gutter = uint32_t(kFragmentBoxGutter);
    f->boxes = prRectPackCreate(&boxes);
    f->paths = o.paths;
    f->sourceBudget = o.sourceBudget;
    f->atlasSize = o.atlasSize < kPrDrawFragmentAtlasMinSize ? kPrDrawFragmentAtlasMinSize : o.atlasSize;
    PrDrawAtlasOptions atlas = prDrawAtlasOptionsDefault();
    atlas.size = f->atlasSize;
    f->atlas = prDrawAtlasCreate(&atlas);
    PrPathSparseRasterizerOptions sparse = prPathSparseRasterizerOptionsDefault();
    sparse.kind = o.paths == PrDrawFragmentPaths_Tiles ? PrPathSparseKind_Segments : PrPathSparseKind_Coverage;
    sparse.tileExtent.x = sparse.tileExtent.y =
        o.paths == PrDrawFragmentPaths_Tiles ? kFragmentSegmentTile : kFragmentStripTile;
    f->sparse = prPathSparseRasterizerCreate(&sparse);
    f->lists = prDrawGlyphCacheCreate(o.glyphDecoder);
    f->tessellator = prPathTessellatorCreate();
    f->shape = prPathCreate();
    f->region = prPathCreate();
    return f;
}

void fragmentDestroy(Fragment* f) {
    fragmentResizePrepared(f, 0);
    f->tableIndex.reset();
    f->layerIndex.reset();
    f->ramps.reset();
    f->rampIndex.reset();
    f->pageTextures.reset();
    f->cursors.reset();
    f->evictable.reset();
    f->pageReaders.reset();
    prDrawAtlasDestroy(f->atlas);
    prRectPackDestroy(f->boxes);
    prPathSparseRasterizerDestroy(f->sparse);
    prPathPolylineReset(&f->polyline);
    prDrawGlyphCacheDestroy(f->lists);
    prPathTessellatorDestroy(f->tessellator);
    prPathDestroy(f->shape);
    prPathDestroy(f->region);
    prPathPolylineReset(&f->centerline);
    PrPathPolyline* polylines[] = {&f->fill, &f->aligned, &f->strokeRegion, &f->combined, &f->cut, &f->landed};
    for (PrPathPolyline* polyline : polylines)
        prPathPolylineReset(polyline);
    prMemoryFree(f);
}

// Forgets every texture, the kept layers' among them, for example after the host loses its device. The next build
// recreates the textures that it draws with. No frame is alive.
void fragmentForgetResources(Fragment* f) {
    fragmentResizePrepared(f, f->prepared.count);
    prDrawAtlasClear(f->atlas);
    f->pageTextures.clear();
    f->pagesCreated = 0;
    f->pageReaders.clear();
}

// Releases a reference to what a frame learns of how a command buffer ended, and frees it with the last reference.
void endedRelease(FragmentEnded* e) {
    if (e->references.fetchSub(1) != 1)
        return;
    e->claims.reset();
    prMemoryFree(e);
}

// Called once the command buffer of a build has ended. A cancellation rolls back the build's claims of host layers, so
// that a later build draws what the cancelled one would have, unless a later claim has raised the revision since, and
// marks the cancellation for the frame's next build.
void buildEnded(void* PR_NULLABLE context, PrGpuOutcome outcome, double) {
    FragmentEnded* e = static_cast<FragmentEnded*>(context);
    if (outcome == PrGpuOutcome_Cancelled) {
        for (const FragmentClaim& c : e->claims) {
            Atomic<uint64_t>* drawn = reinterpret_cast<Atomic<uint64_t>*>(c.drawn);
            uint64_t expected = c.claimed;
            drawn->cas(expected, c.held);
        }
        e->cancelled.store(1);
    }
    endedRelease(e);
}

// Releases the pages that the storage's last build read, which other builds may then empty.
void releasePages(Fragment* f, FragmentFrameStorage* b) {
    for (uint32_t page = 0; page < b->pagesRead.count; ++page) {
        if (b->pagesRead.data[page] && page < f->pageReaders.count && f->pageReaders.data[page] != 0)
            --f->pageReaders.data[page];
    }
    b->pagesRead.clear();
}

// Frees the storage, and releases the pages that its last build read.
void storageDestroy(Fragment* f, FragmentFrameStorage* b) {
    releasePages(f, b);
    if (b->ended != nullptr)
        endedRelease(b->ended);
    b->ended = nullptr;
    b->kept.reset();
    b->keptIndex.reset();
    b->keptTextures.reset();
    b->keptDrawnTextures.reset();
    b->pagesRead.reset();
    b->claims.reset();
    b->releases.reset();
    b->instances.reset();
    b->values.reset();
    b->coverage.reset();
    b->tileData.reset();
    b->paints.reset();
    b->clips.reset();
    b->clipShapes.reset();
    b->shapes.reset();
    b->pieces.reset();
    b->maps.reset();
    b->mapData.reset();
    b->mapIndices.reset();
    b->rampTables.reset();
    b->rampCells.reset();
    b->rampPieces.reset();
    b->rampColors.reset();
    b->textures.reset();
    b->hostTextures.reset();
    b->ycbcrs.reset();
    b->planes.reset();
    b->layers.reset();
    b->atlases.reset();
    b->passes.reset();
    b->filters.reset();
    b->filterData.reset();
    b->requests.reset();
    b->instancePasses.reset();
    b->closed.reset();
    b->sorted.reset();
    b->ordered.reset();
    prMemoryFree(b);
}

// Builds the frame that draws the part of the list over the target into the storage, and describes it in `out`. A
// backdrop reads what lies beneath the target in the form that the target's `beneath` gives: a color that the frame
// draws itself, the host's texture in the frame's beneath layer, or the host's drawing at the start of the passes
// marked for it. Without it, what lies beneath is transparent. The frame stays valid until the storage's next build.
// The requests' texels stay valid until the next build with any storage.
void fragmentBuild(Fragment* f, const PrDrawList* list, const PrDrawPart& part, const PrDrawTarget& target,
        FragmentFrameStorage* b, FragmentFrame* out) {
    uint32_t width = target.extent.x;
    uint32_t height = target.extent.y;
    b->instances.clear();
    b->values.clear();
    b->coverage.clear();
    b->tileData.clear();
    b->paints.clear();
    b->clips.clear();
    b->clipShapes.clear();
    b->shapes.clear();
    b->pieces.clear();
    b->maps.clear();
    b->mapData.clear();
    b->mapIndices.clear();
    b->rampTables.clear();
    b->rampCells.clear();
    b->rampPieces.clear();
    b->rampColors.clear();
    b->textures.clear();
    b->hostTextures.clear();
    b->ycbcrs.clear();
    b->planes.clear();
    b->layers.clear();
    b->atlases.clear();
    b->passes.clear();
    b->filters.clear();
    b->filterData.clear();
    b->requests.clear();
    b->instancePasses.clear();
    b->closed.clear();
    b->pathFills = 0;
    b->hiddenInstances = 0;
    b->cutInstances = 0;
    b->beneath = 0;
    b->listSplits = 0;
    // The command buffer of the frame's last build was submitted or cancelled. A cancelled one drew none of the kept
    // layers that the build drew. Its pages may be emptied once this build has found what it reads.
    b->releases.clear();
    if (b->ended != nullptr) {
        if (b->ended->cancelled.load() != 0)
            fragmentDropDrawnKept(b);
        endedRelease(b->ended);
        b->ended = nullptr;
    }
    b->keptDrawnTextures.clear();
    b->claims.clear();
    releasePages(f, b);
    b->keptReads = 0;
    b->keptReadPixels = 0;
    b->keptDrawn = 0;
    ++f->build;
    if ((f->reference & PrDrawFragmentReferenceFlag_WalkEmbeds) == 0 &&
            (f->prepared.count == 0 || f->embedded * 4 > f->prepared.count)) {
        uint32_t count = f->prepared.count == 0 ? 1024 : f->prepared.count;
        while (f->embedded * 4 > count)
            count *= 2;
        fragmentResizePrepared(f, count);
    }
    f->embedded = 0;
    f->ramps.clear();
    f->rampIndex.clear();
    f->tableIndex.clear();
    f->layerIndex.index.clear();
    prDrawAtlasNext(f->atlas);
    for (uint32_t page = 0; page < f->pageReaders.count; ++page) {
        if (f->pageReaders.data[page] != 0)
            prDrawAtlasKeepPage(f->atlas, page);
    }
    prDrawGlyphCacheBegin(f->lists);
    FragmentWalk w{};
    w.f = f;
    w.b = b;
    w.target = PrIRect{0, 0, int32_t(width), int32_t(height)};
    w.extended = target.format == PrPixelFormat_RgbaF16;
    w.transforms.push(part.transform);
    w.clips.push(fragmentClipOfBox(w, w.target));
    w.opacities.push(1);
    w.layers.push(0);
    w.knockouts.push(false);
    w.tracks.push(false);
    w.drawn.push(PrIRect{0, 0, 0, 0});
    w.composite = PrDrawComposite_SourceOver;
    w.blendMode = PrDrawBlendMode_Normal;
    w.beneath = target.beneath;
    w.passes.push(fragmentAddPass(w, FragmentPass{}));
    // A group that reads what lies beneath it reads what the list drew before it, over what the host provides. The
    // target cannot be read while preparing, so a list with such a group draws into a layer of its own, which then
    // draws over the target. So does a list that reads the destination on a device that cannot read its target, whose
    // reads read snapshots of the layer.
    const PrDrawCommand* commands = prDrawListCommands(list) + part.first;
    uint32_t count = part.count;
    bool destination = !f->targetReads && prDrawListReadsDestination(list, &part.transform, !w.extended);
    bool backdrops = prDrawListReadsBackdrop(list);
    bool root = width != 0 && height != 0 && (backdrops || destination);
    PrDrawLayerCause rootCause = backdrops ? PrDrawLayerCause_Backdrop : PrDrawLayerCause_Snapshot;
    uint32_t rootTexture = root ? fragmentEnterLayer(w, w.target, rootCause, false) : 0;
    w.root = root ? w.layers.last() : 0;
    if (root)
        w.tracks.last() = true;
    w.list = list;
    fragmentRunCommands(w, commands, count);
    if (root) {
        fragmentLeaveLayer(w);
        float color[4];
        FragmentPaint r = fragmentLayerPaint(w, 1, color);
        fragmentCompositeLayer(w, rootTexture, w.target, r, color);
    }
    fragmentClosePass(w, w.passes.last());
    fragmentShareLayers(w);
    fragmentOrderPasses(w);
    fragmentTrimHidden(w);
    finishRequests(w);
    fragmentEvictKept(w);
    for (uint32_t page = 0; page < b->pagesRead.count; ++page) {
        if (!b->pagesRead.data[page])
            continue;
        while (f->pageReaders.count <= page)
            f->pageReaders.push(0);
        ++f->pageReaders.data[page];
    }
    prDrawGlyphCacheEnd(f->lists);
    w.transforms.reset();
    w.clips.reset();
    w.clipShapes.reset();
    w.opacities.reset();
    w.layers.reset();
    w.knockouts.reset();
    w.tracks.reset();
    w.drawn.reset();
    w.passes.reset();
    w.groups.reset();
    w.stacked.reset();
    w.rampColors.reset();
    w.snapshotRects.reset();
    describe(b, width, height, out);
    if ((f->reference & PrDrawFragmentReferenceFlag_GeneralPipeline) == 0)
        fragmentOrderClasses(w, *out);
    fragmentSpanLayers(w);
    w.kernels.reset();
}

// ---------------------------------------------------------------------------------------------------------------------
// The renderer

// The renderer: what builds its frames, and its state on its device.
struct FragmentRenderer : PrDrawRenderer {
    PrGpuDevice* device;
    FragmentDevice* state;              // what the renderer keeps on its device
    Fragment* fragment;
};

// A frame: the data that the build produced, the storage that it points into, and a reference to each of the host's
// textures that it draws, held until the frame is prepared again or destroyed.
struct FragmentDrawFrame : PrDrawFrame {
    FragmentRenderer* renderer;
    FragmentFrameStorage* storage;
    FragmentFrame built;
    RawArray<PrGpuTexture> held;
};

// Releases the frame's first `count` references to the host's textures.
void releaseHostTextures(FragmentDrawFrame* frame, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        prGpuTextureRelease(frame->renderer->device, frame->held.data[i]);
    frame->held.erase(0, count);
}

// Replaces the references that the frame holds with references to the host's textures that its build reads, those that
// it resolves among them. The new references are taken before the old ones are released. A texture that only the frame
// held therefore stays alive if the frame draws it again.
void holdHostTextures(FragmentDrawFrame* frame) {
    uint32_t old = frame->held.count;
    for (uint32_t i = 0; i < frame->built.hostTextureCount; ++i) {
        PrGpuTexture texture = frame->built.hostTextures[i];
        prGpuTextureRetain(frame->renderer->device, texture);
        frame->held.push(texture);
    }
    for (uint32_t i = 0; i < frame->built.ycbcrCount; ++i) {
        PrGpuTexture texture = frame->built.ycbcrs[i].texture.texture;
        prGpuTextureRetain(frame->renderer->device, texture);
        frame->held.push(texture);
    }
    releaseHostTextures(frame, old);
}

PrGpuDevice* rendererDevice(const PrDrawRenderer* renderer) {
    return static_cast<const FragmentRenderer*>(renderer)->device;
}

void destroyFrame(PrDrawFrame* handle) {
    FragmentDrawFrame* frame = static_cast<FragmentDrawFrame*>(handle);
    FragmentRenderer* r = frame->renderer;
    fragmentDeviceReleaseFrame(r->state, &frame->built);
    // The frame's kept layers go with it.
    RawArray<uint32_t>& releases = frame->storage->releases;
    releases.clear();
    for (const FragmentKeptLayer& k : frame->storage->kept)
        releases.push(k.texture);
    fragmentDeviceReleaseKept(r->state, releases.data, releases.count);
    storageDestroy(r->fragment, frame->storage);
    releaseHostTextures(frame, frame->held.count);
    frame->held.reset();
    prMemoryFree(frame);
}

PrStatus prepare(PrDrawFrame* handle, const PrDrawList* list, const PrDrawPart* part, const PrDrawTarget* target) {
    FragmentDrawFrame* frame = static_cast<FragmentDrawFrame*>(handle);
    FragmentRenderer* r = frame->renderer;
    fragmentBuild(r->fragment, list, *part, *target, frame->storage, &frame->built);
    holdHostTextures(frame);
    fragmentDevicePrepare(r->state, &frame->built, target->commands, target->format, target->beneath);
    // A build that drew kept layers or claimed host layers learns whether its command buffer is cancelled.
    FragmentFrameStorage* b = frame->storage;
    if (b->keptDrawnTextures.count != 0 || b->claims.count != 0) {
        FragmentEnded* ended = allocZeroed<FragmentEnded>();
        ended->references.store(2);
        ended->claims.append(b->claims.span());
        b->ended = ended;
        prGpuCommandsOnDone(target->commands, buildEnded, ended);
    }
    return PrStatus_Ok;
}

void render(PrDrawFrame* handle, PrGpuPass* pass, PrIVec2 origin) {
    FragmentDrawFrame* frame = static_cast<FragmentDrawFrame*>(handle);
    FragmentRenderer* r = frame->renderer;
    fragmentDeviceRender(r->state, &frame->built, pass, origin);
}

void dropResources(PrDrawRenderer* renderer) {
    FragmentRenderer* r = static_cast<FragmentRenderer*>(renderer);
    fragmentForgetResources(r->fragment);
    fragmentDeviceDropResources(r->state);
}

void stats(const PrDrawFrame* handle, PrDrawStats* out) {
    const FragmentDrawFrame* frame = static_cast<const FragmentDrawFrame*>(handle);
    const FragmentFrame& f = frame->built;
    fragmentDeviceStats(frame->renderer->state, &f, out);
    out->primitives = f.instanceCount;
    out->records = f.paintCount + f.clipCount;
    out->pathFills = frame->storage->pathFills;
    out->hiddenInstances = frame->storage->hiddenInstances;
    out->cutInstances = frame->storage->cutInstances;
    out->keptLayers = frame->storage->keptReads;
    out->keptLayerPixels = frame->storage->keptReadPixels;
    out->keptLayersDrawn = frame->storage->keptDrawn;
    out->keptTexels = frame->storage->keptTexels;
    uint64_t bytes = uint64_t(f.instanceCount) * sizeof(FragmentInstance) + uint64_t(f.valueCount) * 4 +
        f.coverageCount + uint64_t(f.tileDataCount) * 4 + uint64_t(f.paintCount) * sizeof(FragmentPaint) +
        uint64_t(f.clipCount) * sizeof(FragmentClip) + uint64_t(f.clipShapeCount) * 4 +
        uint64_t(f.shapeCount) * sizeof(FragmentClipShape) + uint64_t(f.pieceCount) * sizeof(FragmentPiece) +
        uint64_t(f.mapCount) * sizeof(FragmentMap) + uint64_t(f.mapDataCount) * 4 + uint64_t(f.mapIndexCount) * 4 +
        uint64_t(f.rampCount) * (kFragmentRampResolution + 1) * sizeof(PrColor16) +
        uint64_t(f.rampCount) * (kFragmentRampResolution + 2) * 4 +
        uint64_t(f.rampPieceCount) * sizeof(PrDrawRampPiece) + uint64_t(f.rampColorCount) * sizeof(PrColor16) +
        uint64_t(f.textureCount) * sizeof(FragmentTexture) +
        uint64_t(f.filterCount) * sizeof(FragmentFilter) + uint64_t(f.filterDataCount) * 4;
    for (uint32_t i = 0; i < f.requestCount; ++i) {
        const FragmentTextureRequest& r = f.requests[i];
        bytes += uint64_t(r.texels.extent.x) * r.texels.extent.y * prPixelFormatSize(r.format);
    }
    out->uploadBytes = bytes;
}

PrDrawFrame* createFrame(PrDrawRenderer* renderer) {
    FragmentDrawFrame* frame = allocZeroed<FragmentDrawFrame>();
    frame->destroyFn = destroyFrame;
    frame->prepareFn = prepare;
    frame->renderFn = render;
    frame->statsFn = stats;
    frame->renderer = static_cast<FragmentRenderer*>(renderer);
    frame->storage = allocZeroed<FragmentFrameStorage>();
    return frame;
}

void destroyRenderer(PrDrawRenderer* renderer) {
    FragmentRenderer* r = static_cast<FragmentRenderer*>(renderer);
    fragmentDestroy(r->fragment);
    fragmentDeviceDestroy(r->state);
    prMemoryFree(r);
}

FragmentRenderer* createRenderer(FragmentDevice* device, const PrDrawFragmentOptions* PR_NULLABLE options) {
    FragmentRenderer* r = allocZeroed<FragmentRenderer>();
    r->state = device;
    r->fragment = fragmentCreate(options != nullptr ? *options : prDrawFragmentOptionsDefault());
    r->fragment->targetReads = fragmentDeviceReadsTarget(device);
    r->fragment->border = fragmentDeviceAddressesBorder(device);
    r->fragment->slots = fragmentDeviceHasSlots(device);
    r->destroyFn = destroyRenderer;
    r->frameCreateFn = createFrame;
    r->name = "fragment";
    r->deviceFn = rendererDevice;
    r->dropResourcesFn = dropResources;
    return r;
}

} // namespace

void fragmentRendererSetReference(PrDrawRenderer* renderer, PrDrawFragmentReferenceFlags reference) {
    PR_ASSERT(renderer->frameCreateFn == createFrame && "the renderer is the fragment renderer");
    Fragment* f = static_cast<FragmentRenderer*>(renderer)->fragment;
    PR_ASSERT(f->build == 0 && "the renderer has built no frame");
    f->reference = reference;
}

} // namespace pr_impl

using namespace pr_impl;

PrDrawFragmentOptions prDrawFragmentOptionsDefault(void) {
    PrDrawFragmentOptions options{};
    options.paths = PrDrawFragmentPaths_Tiles;
    options.atlasSize = 1024;
    options.sourceBudget = uint64_t(1) << 23;
    return options;
}

PrStatus prDrawFragmentCreate(PrGpuDevice* device, const PrDrawFragmentOptions* PR_NULLABLE options,
        PrDrawRenderer* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    FragmentDevice* state = nullptr;
    PrStatus status = fragmentDeviceCreate(device, &state);
    if (status != PrStatus_Ok)
        return status;
    FragmentRenderer* renderer = createRenderer(state, options);
    renderer->device = device;
    *out = renderer;
    return PrStatus_Ok;
}
