// The CPU executor: runs a plan's passes in order on pixels in memory.
//
// A Draw pass splits its surface into bands of rows, which the pool's threads draw at once: each band draws every run
// of the pass's stream that reaches it, in order, clipped to the band, so bands never share a pixel
// (draw_cpu_stream.h). The coverage of the pass's path tiles is computed once, before its bands draw. A Step pass
// computes a filter's steps (draw_cpu_steps.h). Surfaces' texels live in memory: the target's are the caller's, Kept
// surfaces' are kept under their keys, and Transient ones come from a pool that the frame keeps, with rows padded to
// whole chunks.

#include "draw/backends/cpu/src/draw_cpu_executor.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/color_space.h"
#include "pr/draw_lower.h"
#include "pr/float.h"
#include "pr/hash_index.h"
#include "pr/mem.h"
#include "pr/path_polyline.h"
#include "pr/raw_array.h"
#include "pr/sort.h"
#include "pr/texture_ycbcr.h"

#include "draw/backends/cpu/src/draw_cpu_pixels.h"
#include "draw/backends/cpu/src/draw_cpu_sample.h"
#include "draw/backends/cpu/src/draw_cpu_steps.h"
#include "draw/backends/cpu/src/draw_cpu_stream.h"

namespace pr_impl {
namespace {

// The fewest rows of a band that one thread draws at a time, and the bands that each thread of a pass gets, so that
// threads that finish early take more.
constexpr uint32_t kBandMinRows = 32;
constexpr uint32_t kBandsPerThread = 4;

// ---------------------------------------------------------------------------------------------------------------------
// Storage

// Texels that the executor owns, over `box` in `format`, each row padded to whole chunks.
struct Texels {
    uint64_t key;
    uint8_t* PR_NULLABLE data;
    size_t size;
    PrIRect box;
    PrPixelFormat format;
    uint32_t room;              // the pixels of a row
};

DrawCpuPixels pixelsOf(const Texels& t) {
    return DrawCpuPixels{t.data, size_t(t.room) * prPixelFormatSize(t.format), t.box, t.format, t.room};
}

// Makes `t` hold `box` in `format`, keeping its storage if it is large enough, and zeroed unless `cleared`, as it is
// when a pass clears it first.
void shape(Texels& t, PrIRect box, PrPixelFormat format, bool cleared) {
    t.room = alignUp(uint32_t(prIRectWidth(box)), kDrawCpuChunk);
    size_t size = size_t(t.room) * uint32_t(prIRectHeight(box)) * prPixelFormatSize(format);
    if (t.size < size || t.data == nullptr) {
        prMemoryFree(t.data);
        t.data = static_cast<uint8_t*>(prMemoryAlloc(size != 0 ? size : 1));
        t.size = size;
    }
    if (!cleared)
        prMemZero(t.data, size);
    t.box = box;
    t.format = format;
}

// ---------------------------------------------------------------------------------------------------------------------
// The executor and its frames

struct CpuExecutor : PrDrawExecutor {
    DrawCpuTasks tasks;
};

// A thread's scratch.
struct Worker {
    DrawCpuStreamScratch stream;
};

// An image's texture as the frame reads it.
struct Image {
    uint32_t id;                        // the texture's id
    DrawCpuTexture texture;
};

// A surface as one run of a plan holds it.
struct SurfaceState {
    DrawCpuPixels pixels;
    Texels* PR_NULLABLE transient;                 // taken from the frame's pool
    DrawCpuTexture texture;                        // its texels sampled as an image, while `sampled`
    uint8_t* PR_NULLABLE mips[kDrawCpuMaxLevels];  // the storage of the texture's levels after the first
    bool sampled;
};

struct CpuFrame : PrDrawExecutorFrame {
    CpuExecutor* executor;
    const PrDrawPlan* PR_NULLABLE plan;    // prepared and not yet rendered
    PrDrawBeneath beneath;
    bool hasBeneath;
    RawArray<Texels> kept;                  // Kept surfaces' texels, by key
    RawArray<Texels*> pool;                 // transient storage not in use
    RawArray<Texels*> storage;              // every transient storage that the frame allocated
    RawArray<Worker*> workers;
    RawArray<Image> images;
    KeyIndex imageIndex;

    // What the host drew beneath the target for each pass of the prepared plan that has it draw
    // (PrDrawPassFlag_Beneath), by pass: a texture of the device, or none.
    RawArray<PrGpuTexture> beneathTextures;

    // One run of a plan: its surfaces and views, and by pass, the Transient surfaces that open before it and close
    // after it.
    RawArray<SurfaceState> surfaces;
    RawArray<DrawCpuView> views;
    RawArray<uint32_t> opens;
    RawArray<uint32_t> openStarts;
    RawArray<uint32_t> closes;
    RawArray<uint32_t> closeStarts;

    // A pass's stream (DrawCpuStream): its instances, each run's first byte, its records, its cells' coverage, the
    // views of its slots, and the textures of its images.
    RawArray<uint8_t> streamInstances;
    RawArray<uint32_t> streamFirsts;
    RawArray<uint8_t> streamRecords;
    RawArray<float> streamCells;
    RawArray<const DrawCpuView*> streamViews;
    RawArray<const DrawCpuTexture*> streamViewTextures;
    RawArray<const DrawCpuTexture*> streamImages;

    PrDrawStats stats;
};

Worker* newWorker() {
    return allocZeroed<Worker>();
}

void destroyWorker(Worker* w) {
    prMemoryFree(w);
}

// ---------------------------------------------------------------------------------------------------------------------
// Images and textures of surfaces

// Returns the texture that the frame holds for a plan's image, read on first use in a run of a plan, or null if it
// holds nothing that the executor samples.
const DrawCpuTexture* PR_NULLABLE imageTexture(const CpuFrame* frame, const PrDrawPlanImage& image) {
    uint32_t found = frame->imageIndex.find(image.texture.id,
        [&](uint32_t i) { return uint64_t(frame->images.data[i].id); });
    if (found == kHashMissing)
        return nullptr;
    const DrawCpuTexture& texture = frame->images.data[found].texture;
    return texture.levelCount != 0 ? &texture : nullptr;
}

// Returns the texels of a texture of the device, in place, or a level without data.
DrawCpuLevel levelOf(PrGpuDevice* device, PrGpuTexture texture, PrGpuFormat* PR_NULLABLE format = nullptr) {
    PrGpuNativeTexture native{};
    if (!prGpuTextureNative(device, texture, PrGpuNativeTextureKind_Pixels, &native))
        return DrawCpuLevel{};
    if (format != nullptr)
        *format = prGpuFormatPlain(native.pixels.format);
    const PrPixels& p = native.pixels.pixels;
    return DrawCpuLevel{p.data, p.stride, p.extent.x, p.extent.y};
}

// Reads a picture of Y'CbCr in its planes, in place.
void loadPlanes(PrGpuDevice* device, const PrDrawPlanImage& image, DrawCpuTexture& texture) {
    uint32_t planes = prGpuFormatPlaneCount(image.format);
    DrawCpuLevel levels[3];
    for (uint32_t k = 0; k < planes; ++k) {
        levels[k] = levelOf(device, prGpuTexturePlane(device, image.texture, k));
        if (levels[k].data == nullptr)
            return;
    }
    texture.planar = true;
    texture.alpha = PrTextureAlpha_None;
    bool bytes = image.format == PrGpuFormat_Gbr8Biplanar420 || image.format == PrGpuFormat_Gbr8Triplanar420;
    texture.sampleBytes = bytes ? 1 : 2;
    texture.chromaCount = planes - 1;
    for (uint32_t k = 1; k < planes; ++k)
        texture.chroma[k - 1] = levels[k];
    prTextureYcbcrMatrix(&image.ycbcr, texture.matrix);
    texture.chromaScale = PrVec2{
        1.0f / float(1u << image.ycbcr.subsamplingX), 1.0f / float(1u << image.ycbcr.subsamplingY),
    };
    texture.chromaShift = prColorYcbcrChromaShift(&image.ycbcr);
    texture.levels[0] = levels[0];
    texture.levelCount = 1;
}

// Reads the texture of a plan's image through the device, in place: its levels, each read through a view of that level,
// or the planes of a picture of Y'CbCr. A texture of a format that the executor does not sample reads as none.
void loadImage(CpuFrame* frame, const PrDrawPlanImage& image) {
    PrGpuDevice* device = frame->executor->device;
    uint32_t id = image.texture.id;
    if (id == 0)
        return;
    uint32_t found = frame->imageIndex.find(id, [&](uint32_t i) { return uint64_t(frame->images.data[i].id); });
    if (found != kHashMissing)
        return;
    frame->images.push(Image{id, {}});
    frame->imageIndex.insert(id, frame->images.count - 1);
    DrawCpuTexture& texture = frame->images.last().texture;
    if (device == nullptr || id == 0)
        return;
    if (prGpuFormatFamily(image.format) == PrGpuFormatFamily_Planar) {
        loadPlanes(device, image, texture);
        return;
    }
    PrGpuFormat format{};
    DrawCpuLevel first = levelOf(device, image.texture, &format);
    switch (format) {
        case PrGpuFormat_Rgba8: texture.format = PrPixelFormat_Rgba8; break;
        case PrGpuFormat_Bgra8: texture.format = PrPixelFormat_Bgra8; break;
        case PrGpuFormat_R8: texture.format = PrPixelFormat_R8; break;
        case PrGpuFormat_Rgba16F: texture.format = PrPixelFormat_RgbaF16; break;
        default: return;
    }
    if (first.data == nullptr)
        return;
    texture.alpha = image.alpha;
    texture.levels[0] = first;
    texture.levelCount = 1;
    for (uint32_t level = 1; level < image.levelCount && level < kDrawCpuMaxLevels; ++level) {
        PrGpuTexture view{};
        PrGpuTextureViewDesc levelView{
            .kind = PrGpuTextureKind_2d,
            .subresources = PrGpuSubresources{.firstLevel = uint8_t(level), .levels = 1, .layers = 1},
        };
        if (prGpuTextureCreateView(device, image.texture, &levelView, &view) != PrStatus_Ok)
            break;
        DrawCpuLevel held = levelOf(device, view);
        prGpuTextureRelease(device, view);
        if (held.data == nullptr)
            break;
        texture.levels[texture.levelCount++] = held;
    }
}

// Makes a surface's texture, for paints that sample it, with mips if `mipmapped`.
void sampleSurface(SurfaceState& s, bool mipmapped) {
    if (!s.sampled) {
        s.texture = DrawCpuTexture{.alpha = PrTextureAlpha_Premultiplied};
        PrPixelFormat format = s.pixels.format;
        bool sampled = format == PrPixelFormat_Rgba8 || format == PrPixelFormat_Bgra8 || format == PrPixelFormat_R8 ||
            format == PrPixelFormat_RgbaF16;
        if (s.pixels.data == nullptr || prIRectIsEmpty(s.pixels.box) || !sampled)
            return;
        s.texture.format = format;
        s.texture.levels[0] = DrawCpuLevel{
            s.pixels.data, s.pixels.stride, uint32_t(prIRectWidth(s.pixels.box)), uint32_t(prIRectHeight(s.pixels.box)),
        };
        s.texture.levelCount = 1;
        s.sampled = true;
    }
    if (mipmapped && s.texture.levelCount == 1 && s.texture.format != PrPixelFormat_R8)
        drawCpuTextureMips(s.texture, s.mips);
}

// ---------------------------------------------------------------------------------------------------------------------
// Passes

// Writes the instances and records of the pass's stream in the order of its runs and the coverage of its cells, and
// finds the views of its slots and the textures of its images (DrawCpuStream).
DrawCpuStream prepareStream(CpuFrame* frame, const PrDrawPlan* plan, const PrDrawPlanPass& pass,
        const PrDrawStreamPassData& data) {
    frame->streamInstances.resize(data.instanceBytes);
    frame->streamFirsts.resize(data.runCount);
    frame->streamRecords.resize(data.recordBytes);
    frame->streamCells.resize(data.cellCount * kDrawCpuCellFloats);
    frame->streamViews.resize(pass.slotCount);
    frame->streamViewTextures.resize(pass.slotCount);
    frame->streamImages.resize(data.imageCount);
    prDrawStreamWriteInstances(plan->stream, pass.stream, kDrawCpuWhite, nullptr, frame->streamInstances.data,
        frame->streamFirsts.data);
    prDrawStreamWriteRecords(plan->stream, pass.stream, nullptr, nullptr, frame->streamRecords.data);
    drawCpuStreamCells(data, frame->streamCells.data);
    for (uint32_t k = 0; k < pass.slotCount; ++k) {
        const uint32_t at = plan->slots[pass.firstSlot + k];
        frame->streamViews.data[k] = at < frame->views.count ? &frame->views.data[at] : nullptr;
        const PrDrawPlanView& view = plan->views[at];
        const SurfaceState* surface = view.surface != 0 ? &frame->surfaces.data[view.surface - 1] : nullptr;
        frame->streamViewTextures.data[k] = surface != nullptr && surface->sampled ? &surface->texture : nullptr;
    }
    for (uint32_t k = 0; k < data.imageCount; ++k)
        frame->streamImages.data[k] = imageTexture(frame, prDrawStreamImage(plan->stream, data.images[k])->image);
    return DrawCpuStream{
        .stream = plan->stream,
        .data = data,
        .instances = frame->streamInstances.data,
        .firsts = frame->streamFirsts.data,
        .records = frame->streamRecords.data,
        .cells = frame->streamCells.data,
        .cellCount = data.cellCount,
        .views = frame->streamViews.data,
        .viewTextures = frame->streamViewTextures.data,
        .viewCount = pass.slotCount,
        .images = frame->streamImages.data,
        .pages = plan->pages,
        .pageCount = plan->pageCount,
    };
}

void drawPass(CpuFrame* frame, const PrDrawPlan* plan, const PrDrawPlanPass& pass) {
    const DrawCpuPixels& target = frame->surfaces.data[pass.surface].pixels;
    if (target.data == nullptr)
        return;
    // What the bands read: images, the textures of sampled views, ramps and paths.
    PrDrawStreamPassData data;
    prDrawStreamPass(plan->stream, pass.stream, &data);
    for (uint32_t k = 0; k < data.imageCount; ++k)
        loadImage(frame, prDrawStreamImage(plan->stream, data.images[k])->image);
    for (uint32_t k = 0; k < data.slotCount; ++k) {
        const uint32_t surface = plan->views[data.slots[k].view].surface;
        if (!data.slots[k].sampled || surface == 0)
            continue;
        const bool mipmapped = (plan->surfaces[surface - 1].flags & PrDrawSurfaceFlag_Mipmapped) != 0;
        sampleSurface(frame->surfaces.data[surface - 1], mipmapped);
    }
    frame->stats.primitives += data.instanceCount;
    frame->surfaces.data[pass.surface].sampled = false;
    const PrIRect reached = prIRectIntersect(target.box, pass.box);
    if (data.instanceCount == 0 || prIRectIsEmpty(reached))
        return;
    const DrawCpuStream s = prepareStream(frame, plan, pass, data);
    const DrawCpuTasks& tasks = frame->executor->tasks;
    uint32_t height = uint32_t(prIRectHeight(reached));
    uint32_t bandRows = height;
    if (tasks.pool != nullptr && tasks.width > 1) {
        uint32_t bands = tasks.width * kBandsPerThread;
        bandRows = (height + bands - 1) / bands;
        bandRows = bandRows < kBandMinRows ? kBandMinRows : bandRows;
    }
    uint32_t bands = (height + bandRows - 1) / bandRows;
    drawCpuForEach(tasks, bands, [&](uint32_t band, uint32_t thread) {
        PrIRect rows = reached;
        rows.top = reached.top + int32_t(band * bandRows);
        rows.bottom = rows.top + int32_t(bandRows) < reached.bottom ? rows.top + int32_t(bandRows) : reached.bottom;
        drawCpuStreamBand(s, target, rows, frame->workers.data[thread]->stream);
    });
}

void stepPass(CpuFrame* frame, const PrDrawPlan* plan, const PrDrawPlanPass& pass) {
    const DrawCpuPixels& out = frame->surfaces.data[pass.surface].pixels;
    if (out.data == nullptr || pass.stepCount == 0 || pass.stepCount > uint32_t(kPrDrawPassMaxSteps) ||
            pass.step + pass.stepCount > plan->stepCount)
        return;
    const DrawCpuView* inputs[3 * kPrDrawPassMaxSteps] = {};
    for (uint32_t i = 0; i < pass.stepCount; ++i) {
        const PrDrawPlanStep& step = plan->steps[pass.step + i];
        for (uint32_t k = 0; k < 3; ++k) {
            if (step.inputs[k] != 0 && step.inputs[k] <= frame->views.count)
                inputs[3 * i + k] = &frame->views.data[step.inputs[k] - 1];
        }
    }
    // A step leaves the rest of its surface transparent, as a Transient surface that it opens already is.
    if (plan->surfaces[pass.surface].kind != PrDrawSurfaceKind_Transient)
        drawCpuClear(out, out.box);
    drawCpuRunSteps(plan->steps + pass.step, pass.stepCount, plan->stepData, inputs, out, frame->executor->tasks);
    frame->surfaces.data[pass.surface].sampled = false;
}

PrPixelFormat formatOf(const PrDrawPlan* plan, PrDrawSurfaceFormat format) {
    switch (format) {
        case PrDrawSurfaceFormat_Color8: return PrPixelFormat_Rgba8;
        case PrDrawSurfaceFormat_ColorF16: return PrPixelFormat_RgbaF16;
        case PrDrawSurfaceFormat_AlphaF16: return PrPixelFormat_RF32;
        case PrDrawSurfaceFormat_Coverage8: return PrPixelFormat_R8;
        default: return plan->format;
    }
}

// Gives a surface its texels before its first pass.
void openSurface(CpuFrame* frame, const PrDrawPlan* plan, uint32_t index, PrPixels target) {
    const PrDrawPlanSurface& desc = plan->surfaces[index];
    SurfaceState& s = frame->surfaces.data[index];
    PrPixelFormat format = formatOf(plan, desc.format);
    bool drawn = (desc.flags & PrDrawSurfaceFlag_Drawn) != 0;
    switch (desc.kind) {
        case PrDrawSurfaceKind_Target:
            s.pixels = DrawCpuPixels{
                target.data, target.stride, PrIRect{0, 0, int32_t(target.extent.x), int32_t(target.extent.y)},
                plan->format, target.extent.x,
            };
            return;
        case PrDrawSurfaceKind_Kept: {
            Texels* t = nullptr;
            for (Texels& held : frame->kept) {
                if (held.key == desc.key)
                    t = &held;
            }
            if (t == nullptr) {
                frame->kept.push(Texels{desc.key, nullptr, 0, {0, 0, 0, 0}, format, 0});
                t = &frame->kept.last();
                shape(*t, desc.box, format, false);
            } else if (drawn && (!prMemEquals(&t->box, &desc.box, sizeof(PrIRect)) || t->format != format)) {
                shape(*t, desc.box, format, false);
            } else if (!drawn && prIRectWidth(t->box) == prIRectWidth(desc.box) &&
                    prIRectHeight(t->box) == prIRectHeight(desc.box)) {
                // A Kept surface that a plan places elsewhere moves its texels with it.
                t->box = desc.box;
            }
            s.pixels = pixelsOf(*t);
            return;
        }
        case PrDrawSurfaceKind_Beneath: {
            s.pixels = DrawCpuPixels{nullptr, 0, desc.box, format, 0};
            const PrDrawBeneath& b = frame->beneath;
            PrGpuNativeTexture native{};
            PrPixelFormat held{};
            if (!frame->hasBeneath || b.kind != PrDrawBeneathKind_Texture || frame->executor->device == nullptr ||
                    !prGpuTextureNative(frame->executor->device, b.texture, PrGpuNativeTextureKind_Pixels, &native) ||
                    !prGpuFormatToPixelFormat(prGpuFormatPlain(native.pixels.format), &held))
                return;
            // The render's pixel (0, 0) is the texture's texel at `origin`.
            PrPixels texels = native.pixels.pixels;
            PrIRect box = prIRectIntersect(desc.box, PrIRect{
                -b.origin.x, -b.origin.y, int32_t(b.extent.x) - b.origin.x, int32_t(b.extent.y) - b.origin.y,
            });
            box = prIRectIntersect(box, PrIRect{
                -b.origin.x, -b.origin.y, int32_t(texels.extent.x) - b.origin.x, int32_t(texels.extent.y) - b.origin.y,
            });
            if (prIRectIsEmpty(box))
                return;
            s.pixels = DrawCpuPixels{
                texels.data + size_t(box.top + b.origin.y) * texels.stride +
                    size_t(box.left + b.origin.x) * prPixelFormatSize(held),
                texels.stride, box, held, uint32_t(int32_t(texels.extent.x) - b.origin.x - box.left),
            };
            return;
        }
        default: {
            Texels* t = nullptr;
            if (frame->pool.count != 0) {
                t = frame->pool.last();
                frame->pool.pop();
            } else {
                t = allocZeroed<Texels>();
                frame->storage.push(t);
            }
            // A surface that its first pass clears is not zeroed twice.
            bool cleared = desc.firstPass < plan->passCount &&
                (plan->passes[desc.firstPass].flags & PrDrawPassFlag_Clear) != 0;
            shape(*t, desc.box, format, cleared);
            s.transient = t;
            s.pixels = pixelsOf(*t);
            return;
        }
    }
}

// Gives back a Transient surface's texels after its last pass.
void closeSurface(CpuFrame* frame, uint32_t index) {
    SurfaceState& s = frame->surfaces.data[index];
    if (s.transient != nullptr)
        frame->pool.push(s.transient);
    s.transient = nullptr;
    s.pixels.data = nullptr;
    for (uint8_t*& mip : s.mips) {
        prMemoryFree(mip);
        mip = nullptr;
    }
    s.texture = DrawCpuTexture{};
    s.sampled = false;
}

// Lists, for each pass, the Transient surfaces that open before it and close after it.
void listLifetimes(CpuFrame* frame, const PrDrawPlan* plan) {
    const uint32_t passes = plan->passCount;
    frame->openStarts.resize(passes + 1);
    frame->closeStarts.resize(passes + 1);
    prMemZero(frame->openStarts.data, sizeof(uint32_t) * (passes + 1));
    prMemZero(frame->closeStarts.data, sizeof(uint32_t) * (passes + 1));
    auto last = [&](const PrDrawPlanSurface& s) { return s.lastPass < passes ? s.lastPass : passes - 1; };
    for (uint32_t i = 0; i < plan->surfaceCount; ++i) {
        const PrDrawPlanSurface& s = plan->surfaces[i];
        if (s.kind != PrDrawSurfaceKind_Transient || s.firstPass >= passes)
            continue;
        ++frame->openStarts.data[s.firstPass + 1];
        ++frame->closeStarts.data[last(s) + 1];
    }
    for (uint32_t p = 0; p < passes; ++p) {
        frame->openStarts.data[p + 1] += frame->openStarts.data[p];
        frame->closeStarts.data[p + 1] += frame->closeStarts.data[p];
    }
    frame->opens.resize(frame->openStarts.data[passes]);
    frame->closes.resize(frame->closeStarts.data[passes]);
    RawArray<uint32_t> fill;
    fill.resize(passes * 2);
    prMemCopy(fill.data, frame->openStarts.data, sizeof(uint32_t) * passes);
    prMemCopy(fill.data + passes, frame->closeStarts.data, sizeof(uint32_t) * passes);
    for (uint32_t i = 0; i < plan->surfaceCount; ++i) {
        const PrDrawPlanSurface& s = plan->surfaces[i];
        if (s.kind != PrDrawSurfaceKind_Transient || s.firstPass >= passes)
            continue;
        frame->opens.data[fill.data[s.firstPass]++] = i;
        frame->closes.data[fill.data[passes + last(s)]++] = i;
    }
    fill.reset();
}

// ---------------------------------------------------------------------------------------------------------------------
// Frames

void releaseBeneath(CpuFrame* frame);

void destroyFrame(PrDrawExecutorFrame* handle) {
    CpuFrame* frame = static_cast<CpuFrame*>(handle);
    for (Texels& t : frame->kept)
        prMemoryFree(t.data);
    frame->kept.reset();
    for (uint32_t i = 0; i < frame->storage.count; ++i) {
        prMemoryFree(frame->storage.data[i]->data);
        prMemoryFree(frame->storage.data[i]);
    }
    frame->storage.reset();
    frame->pool.reset();
    for (uint32_t i = 0; i < frame->workers.count; ++i)
        destroyWorker(frame->workers.data[i]);
    frame->workers.reset();
    frame->images.reset();
    frame->imageIndex.reset();
    releaseBeneath(frame);
    frame->beneathTextures.reset();
    for (SurfaceState& surface : frame->surfaces) {
        for (uint8_t* mip : surface.mips)
            prMemoryFree(mip);
    }
    frame->surfaces.reset();
    frame->views.reset();
    frame->streamInstances.reset();
    frame->streamFirsts.reset();
    frame->streamRecords.reset();
    frame->streamCells.reset();
    frame->streamViews.reset();
    frame->streamViewTextures.reset();
    frame->streamImages.reset();
    frame->opens.reset();
    frame->openStarts.reset();
    frame->closes.reset();
    frame->closeStarts.reset();
    prMemoryFree(frame);
}

void releaseBeneath(CpuFrame* frame) {
    for (PrGpuTexture texture : frame->beneathTextures) {
        if (texture.id != 0)
            prGpuTextureRelease(frame->executor->device, texture);
    }
    frame->beneathTextures.clear();
}

PrStatus prepareFrame(PrDrawExecutorFrame* handle, const PrDrawPlan* plan, const PrDrawTarget* target) {
    CpuFrame* frame = static_cast<CpuFrame*>(handle);
    // The plan's releases are freed now, since its passes run only if the host submits the commands. The passes run
    // when the render's native draw runs, after the work that the commands hold before it.
    drawCpuFrameRelease(frame, plan);
    frame->plan = plan;
    frame->hasBeneath = target->beneath != nullptr;
    frame->beneath = target->beneath != nullptr ? *target->beneath : PrDrawBeneath{};
    // The host draws what lies beneath into textures of the device, in passes of the commands, which run before the
    // native draw that reads them.
    releaseBeneath(frame);
    const PrDrawBeneath* beneath = target->beneath;
    PrGpuDevice* device = frame->executor->device;
    for (uint32_t i = 0; i < plan->passCount; ++i) {
        const PrDrawPlanPass& pass = plan->passes[i];
        PrGpuTexture texture{};
        PrIRect box = plan->surfaces[pass.surface].box;
        if ((pass.flags & PrDrawPassFlag_Beneath) != 0 && beneath != nullptr && device != nullptr &&
                beneath->kind == PrDrawBeneathKind_Draw && beneath->draw != nullptr && !prIRectIsEmpty(box)) {
            PrGpuTextureDesc desc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(plan->format),
                PrUVec2{uint32_t(prIRectWidth(box)), uint32_t(prIRectHeight(box))},
                PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
            if (prGpuTextureCreate(device, &desc, &texture) == PrStatus_Ok) {
                PrGpuPassDesc passDesc = prGpuPassDescColor(texture, PrGpuLoad_Clear, PrColor{0, 0, 0, 0});
                PrGpuPass* open = prGpuPassBegin(target->commands, &passDesc);
                beneath->draw(beneath->context, open, box);
                prGpuPassEnd(open);
            }
        }
        frame->beneathTextures.push(texture);
    }
    return PrStatus_Ok;
}

// Copies what the host drew beneath the target for the pass into its surface.
void copyBeneath(CpuFrame* frame, uint32_t index, const DrawCpuPixels& to) {
    if (index >= frame->beneathTextures.count || frame->beneathTextures.data[index].id == 0 || to.data == nullptr)
        return;
    PrGpuNativeTexture native{};
    PrPixelFormat format{};
    if (!prGpuTextureNative(frame->executor->device, frame->beneathTextures.data[index], PrGpuNativeTextureKind_Pixels,
            &native) || !prGpuFormatToPixelFormat(prGpuFormatPlain(native.pixels.format), &format))
        return;
    const PrPixels& from = native.pixels.pixels;
    // The texture's texel (0, 0) is the surface's top left.
    DrawCpuPixels source{
        from.data, from.stride,
        PrIRect{to.box.left, to.box.top, to.box.left + int32_t(from.extent.x), to.box.top + int32_t(from.extent.y)},
        format, from.extent.x,
    };
    drawCpuCopy(to, source, to.box);
}

void drawNative(void* PR_NULLABLE context, const PrGpuNativeTarget* native);

struct NativeRender {
    CpuFrame* frame;
    PrIVec2 origin;
};

void renderFrame(PrDrawExecutorFrame* handle, const PrDrawPlan* plan, PrGpuPass* pass, PrIVec2 origin) {
    CpuFrame* frame = static_cast<CpuFrame*>(handle);
    frame->plan = plan;
    NativeRender* render = alloc<NativeRender>();
    *render = NativeRender{frame, origin};
    prGpuPassNativeDraw(pass, PrGpuNativeTargetKind_Pixels, drawNative, render);
}

void drawNative(void* PR_NULLABLE context, const PrGpuNativeTarget* native) {
    NativeRender render = *static_cast<NativeRender*>(context);
    prMemoryFree(context);
    CpuFrame* frame = render.frame;
    const PrDrawPlan* plan = frame->plan;
    PrPixelFormat format{};
    if (plan == nullptr || !prGpuFormatToPixelFormat(prGpuFormatPlain(native->pixels.format), &format) ||
            format != plan->format)
        return;
    PrPixels pixels = native->pixels.pixels;
    if (render.origin.x < 0 || render.origin.y < 0 || uint32_t(render.origin.x) + plan->extent.x > pixels.extent.x ||
            uint32_t(render.origin.y) + plan->extent.y > pixels.extent.y)
        return;
    PrPixels at{
        pixels.data + size_t(render.origin.y) * pixels.stride + size_t(render.origin.x) * prPixelFormatSize(format),
        pixels.stride, plan->extent,
    };
    drawCpuFrameRun(frame, plan, at, frame->hasBeneath ? &frame->beneath : nullptr);
}

void frameStats(const PrDrawExecutorFrame* handle, PrDrawStats* out) {
    const CpuFrame* frame = static_cast<const CpuFrame*>(handle);
    out->devicePasses = frame->stats.devicePasses;
    out->deviceDraws = frame->stats.deviceDraws;
    out->primitives = frame->stats.primitives;
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < frame->storage.count; ++i)
        bytes += frame->storage.data[i]->size;
    for (uint32_t i = 0; i < frame->kept.count; ++i)
        bytes += frame->kept.data[i].size;
    out->surfaceBytes = bytes;
}

PrDrawExecutorFrame* createFrame(PrDrawExecutor* executor) {
    CpuExecutor* cpu = static_cast<CpuExecutor*>(executor);
    CpuFrame* frame = allocZeroed<CpuFrame>();
    frame->destroyFn = destroyFrame;
    frame->prepareFn = prepareFrame;
    frame->renderFn = renderFrame;
    frame->statsFn = frameStats;
    frame->executor = cpu;
    uint32_t threads = cpu->tasks.width < 1 ? 1 : cpu->tasks.width;
    for (uint32_t i = 0; i < threads; ++i)
        frame->workers.push(newWorker());
    return frame;
}

void destroyExecutor(PrDrawExecutor* executor) {
    prMemoryFree(static_cast<CpuExecutor*>(executor));
}

} // namespace

PrDrawExecutor* drawCpuExecutorCreate(PrGpuDevice* PR_NULLABLE device, const PrDrawCpuOptions& options) {
    CpuExecutor* cpu = allocZeroed<CpuExecutor>();
    cpu->destroyFn = destroyExecutor;
    cpu->name = "cpu";
    cpu->capabilities = PrDrawCapabilities{
        .flags = PrDrawExecutorFlag_ReadsDestination | PrDrawExecutorFlag_AlphaSurfaces,
        .maxSurfaceSide = kPrDrawRenderMaxSize,
    };
    cpu->device = device;
    cpu->frameCreateFn = createFrame;
    cpu->tasks = DrawCpuTasks{options.pool, options.pool != nullptr ? prTaskPoolWidth(options.pool) : 1};
    return cpu;
}

void drawCpuFrameRelease(PrDrawExecutorFrame* executorFrame, const PrDrawPlan* plan) {
    CpuFrame* frame = static_cast<CpuFrame*>(executorFrame);
    for (uint32_t i = 0; i < plan->releaseCount; ++i) {
        for (uint32_t k = 0; k < frame->kept.count; ++k) {
            if (frame->kept.data[k].key != plan->releases[i])
                continue;
            prMemoryFree(frame->kept.data[k].data);
            frame->kept.data[k] = frame->kept.last();
            frame->kept.pop();
            break;
        }
    }
}

void drawCpuFrameRun(PrDrawExecutorFrame* executorFrame, const PrDrawPlan* plan, PrPixels target,
        const PrDrawBeneath* PR_NULLABLE beneath) {
    CpuFrame* frame = static_cast<CpuFrame*>(executorFrame);
    frame->hasBeneath = beneath != nullptr;
    frame->beneath = beneath != nullptr ? *beneath : PrDrawBeneath{};
    frame->stats = PrDrawStats{};
    // The surfaces and views of the run, whose texels each surface gets at its first pass.
    frame->surfaces.clear();
    frame->surfaces.reserve(plan->surfaceCount);
    for (uint32_t i = 0; i < plan->surfaceCount; ++i)
        frame->surfaces.push(SurfaceState{});
    frame->views.clear();
    frame->views.reserve(plan->viewCount);
    for (uint32_t i = 0; i < plan->viewCount; ++i) {
        const PrDrawPlanView& v = plan->views[i];
        PrColor c = prColorFromColor16(v.color);
        DrawCpuView view{};
        view.pixels = v.surface != 0 ? &frame->surfaces.data[v.surface - 1].pixels : nullptr;
        view.under = v.under != 0 ? &frame->views.data[v.under - 1] : nullptr;
        view.color[0] = c.r;
        view.color[1] = c.g;
        view.color[2] = c.b;
        view.color[3] = c.a;
        frame->views.push(view);
    }
    // Images are read anew in each run, since their texels may change between renders.
    frame->images.clear();
    frame->imageIndex.clear();
    for (uint32_t i = 0; i < plan->surfaceCount; ++i) {
        const PrDrawPlanSurface& s = plan->surfaces[i];
        // A surface that no pass uses still reads as what it holds: the target, a kept surface, or beneath.
        if (s.kind != PrDrawSurfaceKind_Transient || s.firstPass >= plan->passCount)
            openSurface(frame, plan, i, target);
    }
    listLifetimes(frame, plan);
    for (uint32_t p = 0; p < plan->passCount; ++p) {
        for (uint32_t k = frame->openStarts.data[p]; k < frame->openStarts.data[p + 1]; ++k)
            openSurface(frame, plan, frame->opens.data[k], target);
        const PrDrawPlanPass& pass = plan->passes[p];
        SurfaceState& surface = frame->surfaces.data[pass.surface];
        if ((pass.flags & PrDrawPassFlag_Clear) != 0)
            drawCpuClear(surface.pixels, surface.pixels.box);
        if ((pass.flags & PrDrawPassFlag_Beneath) != 0)
            copyBeneath(frame, p, surface.pixels);
        switch (pass.kind) {
            case PrDrawPassKind_Draw:
                drawPass(frame, plan, pass);
                break;
            case PrDrawPassKind_Step:
                stepPass(frame, plan, pass);
                break;
            case PrDrawPassKind_Copy:
                drawCpuCopy(surface.pixels, frame->surfaces.data[pass.from].pixels, pass.box);
                break;
            default:
                break;
        }
        surface.sampled = false;
        ++frame->stats.devicePasses;
        for (uint32_t k = frame->closeStarts.data[p]; k < frame->closeStarts.data[p + 1]; ++k)
            closeSurface(frame, frame->closes.data[k]);
    }
    for (uint32_t i = 0; i < plan->surfaceCount; ++i)
        closeSurface(frame, i);
    frame->plan = nullptr;
}

} // namespace pr_impl
