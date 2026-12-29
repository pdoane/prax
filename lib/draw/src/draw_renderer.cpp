// Renderers: frames, prepares and renders, the surfaces that frames keep, and what a cancelled command buffer undoes.
// Every executor shares this; it runs only the plans.

#include "pr/draw_renderer.h"
#include "draw/src/draw_renderer.h"

#include "pr/alloc.h"
#include "pr/draw_items.h"
#include "pr/draw_renderer_backend.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/perf.h"

#include "draw/src/draw_atlas.h"
#include "draw/src/draw_color_atlas.h"
#include "draw/src/draw_glyph_cache.h"
#include "draw/src/draw_play.h"
#include "draw/src/draw_ramps.h"
#include "draw/src/draw_streamer.h"

namespace pr_impl {

namespace {

// The side of the atlas's pages, in texels, and the most pages that it holds.
constexpr uint32_t kAtlasSize = 1024;
constexpr uint32_t kAtlasMaxPages = 4;

void endedRelease(DrawEnded* PR_NULLABLE ended) {
    if (ended != nullptr && ended->references.fetchAdd(uint32_t(-1)) == 1)
        prMemoryFree(ended);
}

void onDone(void* PR_NULLABLE context, PrGpuOutcome outcome, double seconds) {
    (void)seconds;
    DrawEnded* ended = static_cast<DrawEnded*>(context);
    ended->cancelled.store(outcome == PrGpuOutcome_Cancelled ? 1u : 0u);
    endedRelease(ended);
}

// Settles the Kept surfaces of the frame's last prepare. If it drew nothing (`undrawn`), as when its commands were
// cancelled or it was Pending, those that it was to draw hold nothing, and are released.
void settleDrawn(DrawFrame& f, bool undrawn) {
    DrawKeptTable& k = f.kept;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < k.surfaces.count; ++i) {
        DrawKeptSurface s = k.surfaces.data[i];
        if (undrawn && s.drawn) {
            k.released.push(s.key);
            k.texels -= s.texels;
            drawKeptRelease(s);
            continue;
        }
        s.drawn = false;
        k.surfaces.data[kept++] = s;
    }
    if (kept != k.surfaces.count) {
        k.surfaces.count = kept;
        k.index.rebuild(kept, [&](uint32_t at) { return k.surfaces.data[at].key; });
    }
}

// Settles the frame's last prepare: if its commands were cancelled, the Kept surfaces that it drew hold nothing, and
// are released. Nothing else that a prepare leaves depends on its commands (PrDrawExecutorFrame), so its plan serves
// again where it drew none.
void settleKept(DrawFrame& f) {
    settleDrawn(f, f.ended != nullptr && f.ended->cancelled.load() != 0);
    endedRelease(f.ended);
    f.ended = nullptr;
}

// Appends to `out` what names the play: its list's id, its values, and the plays that fill its slots, so that two plays
// with equal signatures draw the same.
void appendSignature(RawArray<uint8_t>& out, const PrDrawPlay& play) {
    auto append = [&](const void* bytes, size_t size) {
        out.append(static_cast<const uint8_t*>(bytes), uint32_t(size));
    };
    uint64_t id = play.list != nullptr ? prDrawListId(play.list) : 0;
    append(&id, sizeof(id));
    append(&play.valueCount, sizeof(play.valueCount));
    for (uint32_t i = 0; i < play.valueCount; ++i) {
        const PrDrawValue& v = play.values[i];
        append(&v.key, sizeof(v.key));
        append(&v.flags, sizeof(v.flags));
        if ((v.flags & PrDrawValueFlag_Scroll) != 0)
            append(&v.scroll, sizeof(v.scroll));
        if ((v.flags & PrDrawValueFlag_Opacity) != 0)
            append(&v.opacity, sizeof(v.opacity));
        if ((v.flags & PrDrawValueFlag_Transform) != 0)
            append(&v.transform, sizeof(v.transform));
        if ((v.flags & PrDrawValueFlag_Projection) != 0)
            append(&v.projection, sizeof(v.projection));
    }
    append(&play.slotCount, sizeof(play.slotCount));
    for (uint32_t i = 0; i < play.slotCount; ++i) {
        append(&play.slots[i].key, sizeof(play.slots[i].key));
        appendSignature(out, play.slots[i].play);
    }
}

// Returns what of a target's beneath a plan holds: its kind, a color's color, and whether a function draws it. The plan
// holds no texture and calls no function, which the executor finds in the target as it prepares.
PrDrawBeneath plannedBeneath(const PrDrawTarget& target) {
    if (target.beneath == nullptr)
        return PrDrawBeneath{};
    const PrDrawBeneath& b = *target.beneath;
    return PrDrawBeneath{
        .kind = b.kind,
        .color = b.kind == PrDrawBeneathKind_Color ? b.color : PrColor16{},
        .draw = b.kind == PrDrawBeneathKind_Draw ? b.draw : nullptr,
    };
}

bool sameBeneath(const PrDrawBeneath& a, const PrDrawBeneath& b) {
    return a.kind == b.kind && prMemEquals(&a.color, &b.color, sizeof(a.color)) && (a.draw == nullptr) == (b.draw == nullptr);
}

// Returns true if the frame's plan serves the play again: the same play as last time, by its signature (`signature`),
// for the same target, with nothing in the plan that changes or that the last prepare kept but its textures, which
// drawPlanRefresh reads again.
bool steady(const DrawFrame& f, const PrDrawPlay* PR_NULLABLE play, const RawArray<uint8_t>& signature,
        const PrDrawTarget& target) {
    const DrawPlanStorage& s = f.storage;
    return f.planned && play != nullptr && signature.count == f.play.count &&
        prMemEquals(signature.data, f.play.data, signature.count) && target.extent.x == f.extent.x &&
        target.extent.y == f.extent.y && target.format == f.format && !s.unsettled &&
        s.plan.counts.keptSurfacesDrawn == 0 && sameBeneath(plannedBeneath(target), f.beneath) &&
        (f.renderer->planner.reference & PrDrawPlanReferenceFlag_Replan) == 0;
}

PrStatus prepare(DrawFrame& f, const PrDrawPlay* PR_NULLABLE play, const DrawPart* PR_NULLABLE part, const PrDrawTarget& target) {
    PR_ASSERT(target.commands != nullptr);
    if (target.extent.x > kPrDrawRenderMaxSize || target.extent.y > kPrDrawRenderMaxSize)
        return PrStatus_Limit;
    if (target.format != PrPixelFormat_Rgba8 && target.format != PrPixelFormat_Bgra8 &&
            target.format != PrPixelFormat_RgbaF16)
        return PrStatus_NotSupported;
    // A translating executor draws the play itself, so there is nothing to plan.
    if (f.executor->translateFn != nullptr) {
        PR_ASSERT(play != nullptr && "a translating executor prepares plays");
        PrStatus status = f.executor->translateFn(f.executor, play, &target);
        f.prepared = status == PrStatus_Ok;
        return status;
    }
    DrawRenderer& r = *f.renderer;
    PR_PERF_BEGIN(planning, "draw.plan");
    settleKept(f);
    f.prepared = false;
    DrawPlanStorage& s = f.storage;
    RawArray<uint8_t>& signature = r.signature;
    signature.clear();
    if (play != nullptr)
        appendSignature(signature, *play);
    const DrawPlanRefresh refresh =
        steady(f, play, signature, target) ? drawPlanRefresh(&r.planner, &s) : DrawPlanRefresh_Stale;
    if (refresh != DrawPlanRefresh_Stale) {
        // The same plan, which keeps its id unless its images sample what their textures hold now: its pages changed
        // nothing since, and its releases were freed.
        if (refresh == DrawPlanRefresh_Resolved)
            s.plan.id = ++r.nextPlan;
        for (PrDrawPlanPage& page : s.pages)
            page.changed = PrIRect{0, 0, 0, 0};
        s.releases.clear();
        s.plan.releaseCount = 0;
        // The plan's counts are its own; this prepare did nothing to make it.
        s.stats = PrDrawStats{.plan = s.plan.counts, .keptTexels = f.kept.texels};
    } else {
        uint64_t keep = 0;
        for (const DrawFrame* other : r.frames) {
            if (other != &f && other->planned)
                keep |= other->storage.pageMask;
        }
        DrawPlanDesc desc{
            .play = play,
            .part = part,
            .extent = target.extent,
            .format = target.format,
            .keepPages = keep,
            .beneath = target.beneath,
        };
        drawPlan(&r.planner, &s, &f.kept, desc);
        s.plan.id = ++r.nextPlan;
        f.planned = true;
        f.play.clear();
        f.play.append(signature.data, signature.count);
        f.extent = target.extent;
        f.format = target.format;
        f.beneath = plannedBeneath(target);
    }
    PR_PERF_END(planning);
    f.executor->waits = f.waits;
    PrStatus status = f.executor->prepareFn(f.executor, &s.plan, &target);
    f.prepared = status == PrStatus_Ok;
    // A Pending prepare recorded nothing, so nothing of the frame depends on the commands. Its plan serves again once
    // the device is ready, except for the Kept surfaces that it was to draw, which the next plan draws.
    if (status == PrStatus_Pending) {
        settleDrawn(f, true);
        return status;
    }
    DrawEnded* ended = allocZeroed<DrawEnded>();
    ended->references.store(2);
    f.ended = ended;
    prGpuCommandsOnDone(target.commands, onDone, ended);
    return status;
}

// Returns true if a layer of the play, or of a play that fills one of its slots, reads what lies beneath the render.
bool readsBackdrop(const PrDrawPlay& play) {
    return (drawPlayFlags(play) & PrDrawListFlag_ReadsBackdrop) != 0;
}

// Returns true if an item of the part reads what lies beneath the render.
bool readsBackdrop(const DrawPart& part) {
    for (PrDrawItem item : part.items) {
        if ((prDrawItemFacts(item).flags & PrDrawListFlag_ReadsBackdrop) != 0)
            return true;
    }
    return false;
}

// Prepares the play or the part and renders it over the caller's pixels, as prDrawRendererRenderPixels says.
PrStatus renderPixels(PrDrawRenderer* renderer, const PrDrawPlay* PR_NULLABLE play,
        const DrawPart* PR_NULLABLE part, PrPixels pixels, PrPixelFormat format, RawArray<DrawReadTexture>* PR_NULLABLE read) {
    PR_ASSERT(format == PrPixelFormat_Rgba8 || format == PrPixelFormat_Bgra8 || format == PrPixelFormat_RgbaF16);
    PR_ASSERT(size_t(pixels.extent.x) * prPixelFormatSize(format) <= pixels.stride);
    if (!prDrawRendererRendersInMemory(renderer))
        return PrStatus_NotSupported;
    PrGpuDevice* device = prDrawRendererDevice(renderer);
    // A translating executor draws through another API, not into the pixels' texture.
    PrDrawFrame* frame = prDrawFrameCreate(renderer);
    if (frame->executor->translateFn != nullptr) {
        prDrawFrameDestroy(frame);
        return PrStatus_NotSupported;
    }
    PrGpuFormat gpuFormat = prGpuFormatFromPixelFormat(format);
    PrGpuNativeTexture native{.kind = PrGpuNativeTextureKind_Pixels, .pixels = {pixels, gpuFormat}};
    PrGpuTextureDesc described = prGpuTextureDesc2d(gpuFormat, pixels.extent,
        PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
    PrGpuTexture texture{};
    PrStatus status = prGpuTextureAdopt(device, &native, &described, nullptr, nullptr, &texture);
    PrGpuCommands* commands = nullptr;
    if (status == PrStatus_Ok && !prGpuCommandsBegin(device, nullptr, &commands))
        status = PrStatus_Lost;
    if (status != PrStatus_Ok) {
        prDrawFrameDestroy(frame);
        prGpuTextureRelease(device, texture);
        return status;
    }
    // The caller's pixels lie beneath the render. A backdrop reads a copy of them, which the render does not change.
    PrDrawBeneath beneath{};
    if (play != nullptr ? readsBackdrop(*play) : readsBackdrop(*part)) {
        PrGpuTextureDesc desc = prGpuTextureDesc2d(gpuFormat, pixels.extent, PrGpuTextureUsageFlag_Sampled);
        if (prGpuTextureCreate(device, &desc, &beneath.texture) == PrStatus_Ok) {
            prGpuTextureWrite(device, beneath.texture, PrIVec2{0, 0}, prPixelsView(pixels));
            beneath.kind = PrDrawBeneathKind_Texture;
            beneath.extent = pixels.extent;
        }
    }
    PrDrawTarget target{
        .extent = pixels.extent,
        .format = format,
        .commands = commands,
        .beneath = beneath.kind == PrDrawBeneathKind_Texture ? &beneath : nullptr,
    };
    status = play != nullptr ? prDrawFramePrepare(frame, play, &target) : drawFramePreparePart(frame, part, &target);
    if (status == PrStatus_Ok && read != nullptr) {
        for (const DrawPlanTexture& t : frame->storage.textures) {
            prTextureRetain(t.texture);
            read->push(DrawReadTexture{t.texture, t.changes});
        }
    }
    if (status == PrStatus_Ok) {
        PrGpuSubresources all{};
        prGpuCommandsTextureBarrier(commands, texture, all, PrGpuAccessFlag_ShaderRead,
            PrGpuAccessFlag_ColorAttachment);
        PrGpuPassDesc desc = prGpuPassDescColor(texture, PrGpuLoad_Keep, PrColor{});
        PrGpuPass* pass = prGpuPassBegin(commands, &desc);
        prDrawFrameRender(frame, pass, PrIVec2{0, 0});
        prGpuPassEnd(pass);
        prGpuCommandsTextureBarrier(commands, texture, all, PrGpuAccessFlag_ColorAttachment,
            PrGpuAccessFlag_ShaderRead);
    }
    // A device that draws into memory runs work when it is submitted, so the pixels hold the render after the
    // submission.
    prGpuCommandsSubmit(commands);
    prDrawFrameDestroy(frame);
    prGpuTextureRelease(device, beneath.texture);
    prGpuTextureRelease(device, texture);
    return status;
}

} // namespace

DrawRenderer* drawRendererCreate(PrDrawExecutor* executor, const PrDrawRendererOptions& options) {
    PrDrawRenderer* renderer = allocZeroed<PrDrawRenderer>();
    DrawRenderer& r = *renderer;
    r.executor = executor;
    r.options = options;
    r.planner.capabilities = executor->capabilities;
    r.planner.streamFlags = drawStreamFlagsOf(executor->capabilities.flags);
    r.planner.glyphs = drawGlyphCacheCreate(options.glyphDecoders);
    r.planner.ramps = drawRampsCreate();
    r.planner.surfaceBudget = options.surfaceBudget;
    r.planner.atlas = drawAtlasCreate(DrawAtlasOptions{
        .size = kAtlasSize,
        .maxPages = kAtlasMaxPages,
        .tolerance = kDrawTolerance,
    });
    return renderer;
}

PrStatus drawFramePreparePart(PrDrawFrame* frame, const DrawPart* part, const PrDrawTarget* target) {
    return prepare(*frame, nullptr, part, *target);
}

PrStatus drawRendererRenderPartPixels(PrDrawRenderer* renderer, const DrawPart* part, PrPixels pixels,
        PrPixelFormat format, RawArray<DrawReadTexture>* PR_NULLABLE read) {
    return renderPixels(renderer, nullptr, part, pixels, format, read);
}

} // namespace pr_impl

using namespace pr_impl;

PrDrawRendererOptions prDrawRendererOptionsDefault(void) {
    return PrDrawRendererOptions{.surfaceBudget = 8u << 20};
}

void prDrawRendererDestroy(PrDrawRenderer* PR_NULLABLE renderer) {
    if (renderer == nullptr)
        return;
    DrawRenderer& r = *renderer;
    PR_ASSERT(r.frames.count == 0 && "the renderer's frames are destroyed first");
    drawAtlasDestroy(r.planner.atlas);
    drawGlyphCacheDestroy(r.planner.glyphs);
    drawRampsDestroy(r.planner.ramps);
    drawPlannerReset(&r.planner);
    r.frames.reset();
    r.signature.reset();
    if (r.executor->destroyFn != nullptr)
        r.executor->destroyFn(r.executor);
    prMemoryFree(renderer);
}

PrStringView prDrawRendererName(const PrDrawRenderer* renderer) {
    return renderer->executor->name;
}

PrGpuDevice* prDrawRendererDevice(const PrDrawRenderer* renderer) {
    return renderer->executor->device;
}

bool prDrawRendererRendersInMemory(const PrDrawRenderer* renderer) {
    const PrGpuDevice* device = prDrawRendererDevice(renderer);
    return prGpuDeviceHasNativeTarget(device, PrGpuNativeTargetKind_Pixels) &&
        prGpuDeviceAdoptsTexture(device, PrGpuNativeTextureKind_Pixels) &&
        prGpuDeviceHasNativeTexture(device, PrGpuNativeTextureKind_Pixels);
}

void prDrawRendererSetReference(PrDrawRenderer* renderer, PrDrawPlanReferenceFlags flags) {
    renderer->planner.reference = flags;
}

PrDrawFrame* prDrawFrameCreate(PrDrawRenderer* renderer) {
    PrDrawFrame* frame = allocZeroed<PrDrawFrame>();
    frame->renderer = renderer;
    frame->waits = true;
    frame->executor = renderer->executor->frameCreateFn(renderer->executor);
    renderer->frames.push(frame);
    return frame;
}

void prDrawFrameDestroy(PrDrawFrame* PR_NULLABLE frame) {
    if (frame == nullptr)
        return;
    DrawFrame& f = *frame;
    f.renderer->frames.removeFirst(frame);
    f.executor->destroyFn(f.executor);
    endedRelease(f.ended);
    drawPlanStorageReset(&f.storage);
    for (DrawKeptSurface& s : f.kept.surfaces)
        drawKeptRelease(s);
    f.kept.surfaces.reset();
    f.kept.index.reset();
    f.kept.released.reset();
    drawColorAtlasDestroy(f.kept.colors);
    f.kept.colors = nullptr;
    f.play.reset();
    prMemoryFree(frame);
}

void prDrawFrameSetWaits(PrDrawFrame* frame, bool waits) {
    frame->waits = waits;
}

bool prDrawFrameWaits(const PrDrawFrame* frame) {
    return frame->waits;
}

PrStatus prDrawFramePrepare(PrDrawFrame* frame, const PrDrawPlay* play, const PrDrawTarget* target) {
    return prepare(*frame, play, nullptr, *target);
}

void prDrawFrameRender(PrDrawFrame* frame, PrGpuPass* pass, PrIVec2 origin) {
    PR_ASSERT(frame->prepared && "the frame is prepared");
    frame->executor->renderFn(frame->executor, frame->planned ? &frame->storage.plan : nullptr, pass, origin);
}

PrDrawStats prDrawFrameStats(const PrDrawFrame* frame) {
    PrDrawStats stats = frame->storage.stats;
    if (frame->executor->statsFn != nullptr)
        frame->executor->statsFn(frame->executor, &stats);
    return stats;
}

const PrDrawPlan* PR_NULLABLE prDrawFramePlan(const PrDrawFrame* frame) {
    return frame->prepared && frame->planned ? &frame->storage.plan : nullptr;
}

PrStatus prDrawRendererRenderPixels(PrDrawRenderer* renderer, const PrDrawPlay* play, PrPixels pixels, PrPixelFormat format) {
    return renderPixels(renderer, play, nullptr, pixels, format, nullptr);
}

