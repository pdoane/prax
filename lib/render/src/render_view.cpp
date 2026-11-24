// Views: what outlives a frame for one view of the application's, and the histories that its frames import.

#include "pr/render_view.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"

#include "render/src/render_ray_shadows.h"

namespace pr_impl {

namespace {

// A history of a view: two textures that exchange their parts at each frame, or one buffer, and what continues it.
struct RenderViewHistory {
    PrRawString name;
    RawArray<uint8_t> key;
    PrGpuFormat format;         // of the textures, or Unknown for a buffer
    uint64_t size;              // of the buffer, or 0 for textures
    PrUVec2 extent;             // of the textures
    PrGpuTexture textures[2];
    PrGpuBuffer buffer;
    uint32_t written;           // the texture that the last frame wrote, 0 or 1
    uint32_t frames;            // the frames that the history holds
    uint32_t count;             // the number that the history keeps for its pass
    uint32_t lastIndex;         // the frame of the view that used the history last
    uint32_t generation;        // the view's generation when the history was used last
    bool used;                  // a frame has used the history
};

struct RenderView {
    PrRender* render;
    PrGpuDevice* device;
    RawArray<RenderViewHistory*> histories;     // each allocated alone, so that a history's count stays put

    // The view's last frame, which the next frame continues if it follows at the same extent.
    PrCamera camera;
    PrVec2 jitter;
    PrUVec2 extent;
    uint32_t frames;            // the frames that the view has had
    uint32_t generation;        // counts the resets
    uint32_t lastGeneration;    // the generation of the last frame
};

void releaseHistory(RenderView* v, RenderViewHistory* history) {
    prRawStringReset(&history->name);
    history->key.reset();
    prGpuTextureRelease(v->device, history->textures[0]);
    prGpuTextureRelease(v->device, history->textures[1]);
    prGpuBufferRelease(v->device, history->buffer);
    prMemoryFree(history);
}

// Returns the history `name` of the view, which the call adds if the view has none.
RenderViewHistory* historyNamed(RenderView* v, PrStringView name) {
    for (RenderViewHistory* history : v->histories.span()) {
        if (prRawStringView(&history->name) == name)
            return history;
    }
    RenderViewHistory* added = allocZeroed<RenderViewHistory>();
    added->name = prRawStringCopy(name);
    v->histories.push(added);
    return added;
}

// Marks the history used by `frame`, with `key`, and returns true if it continues from the view's frame before. A
// history that does not continue holds no frames.
bool continueHistory(RenderViewHistory* history, const PrRenderViewFrame& frame, const RenderView& v, PrByteView key) {
    bool sameKey = history->key.count == key.size && (key.size == 0 || prMemEquals(history->key.data, key.data,
        key.size));
    bool continues = history->used && frame.continues && sameKey && history->lastIndex + 1 == frame.index &&
        history->generation == v.generation;
    if (!sameKey) {
        history->key.resize(uint32_t(key.size));
        if (key.size != 0)
            prMemCopy(history->key.data, key.data, key.size);
    }
    history->used = true;
    history->lastIndex = frame.index;
    history->generation = v.generation;
    history->frames = continues ? history->frames + 1 : 0;
    if (!continues)
        history->count = 0;
    return continues;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrRenderView : RenderView {};

PrRenderView* prRenderViewCreate(PrRender* render) {
    PrRenderView* view = allocZeroed<PrRenderView>();
    view->render = render;
    view->device = prRenderDevice(render);
    return view;
}

void prRenderViewDestroy(PrRenderView* PR_NULLABLE view) {
    if (view == nullptr)
        return;
    for (RenderViewHistory* history : view->histories.span())
        releaseHistory(view, history);
    view->histories.reset();
    prMemoryFree(view);
}

void prRenderViewReset(PrRenderView* view) {
    ++view->generation;
}

PrRenderViewFrameDesc prRenderViewFrameDescDefault(void) {
    return PrRenderViewFrameDesc{.camera = {.view = prMatrix4Identity(), .projection = prMatrix4Identity()}};
}

const PrRenderViewFrame* prRenderViewFrame(PrRenderView* view, PrGpuGraph* graph, const PrRenderViewFrameDesc* desc) {
    RenderView& v = *view;
    PrRenderViewFrame* frame = static_cast<PrRenderViewFrame*>(prGpuGraphAlloc(graph, sizeof(PrRenderViewFrame)));
    bool continues = v.frames != 0 && v.lastGeneration == v.generation && v.extent.x == desc->extent.x &&
        v.extent.y == desc->extent.y;
    *frame = PrRenderViewFrame{
        .view = view,
        .camera = desc->camera,
        .extent = desc->extent,
        .jitter = desc->jitter,
        .previousCamera = continues ? v.camera : desc->camera,
        .previousJitter = continues ? v.jitter : desc->jitter,
        .index = v.frames,
        .continues = continues,
    };
    v.camera = desc->camera;
    v.jitter = desc->jitter;
    v.extent = desc->extent;
    v.lastGeneration = v.generation;
    ++v.frames;
    return frame;
}

PrCamera prRenderViewFrameCamera(const PrRenderViewFrame* frame) {
    PrCamera camera = frame->camera;
    if (frame->jitter.x == 0 && frame->jitter.y == 0)
        return camera;
    // Clip space's x and y move by twice the jitter over the extent at w = 1, and its y runs up where the target's runs
    // down.
    float x = 2 * frame->jitter.x / float(frame->extent.x);
    float y = -2 * frame->jitter.y / float(frame->extent.y);
    for (uint32_t column = 0; column < 4; ++column) {
        camera.projection.m[0][column] += x * camera.projection.m[3][column];
        camera.projection.m[1][column] += y * camera.projection.m[3][column];
    }
    return camera;
}

PrGpuGraphTexture prRenderViewFrameMotion(PrRender* render, PrGpuGraph* graph, const PrRenderViewFrame* frame,
        PrGpuGraphTexture depth) {
    PrGpuPipeline pipeline = renderShadowPipeline(render, RenderShadowPipeline_Motion);
    if (pipeline.id == 0 || frame->extent.x == 0 || frame->extent.y == 0)
        return PrGpuGraphTexture{};
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rg16F, frame->extent,
        PrGpuTextureUsageFlag_Storage | PrGpuTextureUsageFlag_Sampled);
    desc.name = "render motion";
    PrGpuGraphTexture motion = prGpuGraphAddTexture(graph, &desc);
    RenderShadowUniforms u{};
    u.view = renderShadowView(frame);
    const RenderShadowBinding bindings[] = {
        {depth, offsetof(RenderShadowUniforms, depth), false},
        {motion, offsetof(RenderShadowUniforms, motion), true},
    };
    renderShadowPass(render, graph, "render motion", pipeline, &u, sizeof(u), frame->extent, bindings, nullptr, 0);
    return motion;
}

PrRenderViewTextures prRenderViewFrameTextures(const PrRenderViewFrame* frame, PrGpuGraph* graph, PrStringView name,
        PrGpuFormat format, PrByteView key) {
    RenderView& v = *frame->view;
    RenderViewHistory* history = historyNamed(&v, name);
    PR_ASSERT(!history->used || history->lastIndex != frame->index);
    bool sized = history->textures[0].id != 0 && history->format == format && history->extent.x == frame->extent.x &&
        history->extent.y == frame->extent.y;
    if (!sized) {
        for (PrGpuTexture& texture : history->textures) {
            prGpuTextureRelease(v.device, texture);
            texture = PrGpuTexture{};
        }
        history->format = format;
        history->extent = frame->extent;
        history->used = false;
        PrGpuTextureDesc desc = prGpuTextureDesc2d(format, frame->extent,
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_Storage);
        desc.name = name;
        for (PrGpuTexture& texture : history->textures) {
            if (prGpuTextureCreate(v.device, &desc, &texture) != PrStatus_Ok) {
                prGpuTextureRelease(v.device, history->textures[0]);
                history->textures[0] = PrGpuTexture{};
                return PrRenderViewTextures{};
            }
        }
    }
    bool continues = continueHistory(history, *frame, v, key);
    uint32_t next = history->written ^ 1u;
    PrRenderViewTextures out{.frames = history->frames};
    if (continues)
        out.previous = prGpuGraphImportTexture(graph, history->textures[history->written], PrGpuAccessFlag_ShaderRead);
    out.next = prGpuGraphImportTexture(graph, history->textures[next], PrGpuAccessFlag_ShaderRead);
    prGpuGraphLeaveTexture(graph, out.next, PrGpuAccessFlag_ShaderRead);
    history->written = next;
    return out;
}

PrRenderViewBuffer prRenderViewFrameBuffer(const PrRenderViewFrame* frame, PrGpuGraph* graph, PrStringView name,
        uint64_t size, PrByteView key) {
    RenderView& v = *frame->view;
    RenderViewHistory* history = historyNamed(&v, name);
    PR_ASSERT(!history->used || history->lastIndex != frame->index);
    if (history->buffer.id == 0 || history->size != size) {
        prGpuBufferRelease(v.device, history->buffer);
        history->buffer = PrGpuBuffer{};
        history->size = size;
        history->used = false;
        PrGpuBufferDesc desc{
            .size = size,
            .usage = PrGpuBufferUsageFlag_Storage,
            .memory = PrGpuMemory_Device,
            .name = name,
        };
        if (prGpuBufferCreate(v.device, &desc, &history->buffer) != PrStatus_Ok) {
            history->buffer = PrGpuBuffer{};
            return PrRenderViewBuffer{};
        }
    }
    continueHistory(history, *frame, v, key);
    PrGpuGraphBuffer buffer = prGpuGraphImportBuffer(graph, history->buffer, PrGpuAccessFlag_ComputeWrite);
    prGpuGraphLeaveBuffer(graph, buffer, PrGpuAccessFlag_ComputeWrite);
    return PrRenderViewBuffer{.buffer = buffer, .frames = history->frames, .count = &history->count};
}
