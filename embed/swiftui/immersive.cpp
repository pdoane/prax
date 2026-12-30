#include "embed/swiftui/immersive.h"

#include "pr/clock_select.h"
#include "pr/geom.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/print.h"
#include "pr/surface.h"
#include "pr/surface_select.h"

#include "swiftui/kImmersiveShaders.h"

using namespace pr;

namespace {

// Where the cube is from the eyes of the viewer as the space opens, in meters: beside the application's window, which
// is before them. The system chooses the origin of the space, so a place is relative to what a frame says.
constexpr PrVec3 kCubePlace{0.95f, 0, -1.5f};
constexpr float kCubeSize = 0.3f;

// The space around it, in linear light, which the layer's format encodes.
constexpr PrColor kSurroundings{0.002f, 0.004f, 0.008f, 1};

struct Space {
    PrClock* PR_NULLABLE clock;
    PrSurfaceSession* PR_NULLABLE session;
    PrGpuDevice* PR_NULLABLE device;
    PrGpuShaderLibrary* PR_NULLABLE library;
    PrGpuSwapChain* PR_NULLABLE swapChain;
    PrGpuPipeline pipeline;
    PrClockTime start;          // when the first frame showed
    PrVec3 eyes;                // where its first view looked from
};

// Makes the pipeline, for the formats of the first frame's textures.
bool makePipeline(Space& s, const PrGpuSwapChainFrame& frame) {
    if (s.pipeline.id != 0)
        return true;
    if (prGpuShaderLibraryCreate(s.device, kImmersiveShaders, sizeof(kImmersiveShaders), &s.library) != PrStatus_Ok)
        return false;
    PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(s.library);
    desc.vertex = "cubeVertex";
    desc.fragment = "cubePixel";
    // Depth is 1 at the near plane and 0 at the far one (PrSurfaceView).
    desc.depthTest = true;
    desc.depthWrite = true;
    desc.depthCompare = PrGpuCompare_Greater;
    desc.formats.colorCount = 1;
    desc.formats.color[0] = prGpuTextureDesc(s.device, frame.color).format;
    desc.formats.depthStencil = prGpuTextureDesc(s.device, frame.depth).format;
    return prGpuPipelineCreateGraphics(s.device, &desc, &s.pipeline) == PrStatus_Ok;
}

// Draws each view of the frame in a pass of its own, which any layout of the layer has room for: views in layers of the
// textures, and views beside each other in one.
void drawViews(const Space& s, PrGpuCommands* commands, const PrSurfaceFrame& frame, const PrGpuSwapChainFrame& target) {
    float turn = float(prClockTimeSince(frame.time, s.start) / 1000) * 0.8f;
    PrMatrix4 size = prMatrix4Scale(PrVec3{kCubeSize, kCubeSize, kCubeSize});
    PrMatrix4 turned = prMatrix4Rotate(PrVec3{0.3f, 1, 0}, turn);
    PrMatrix4 placed =
        prMatrix4Translate(PrVec3{s.eyes.x + kCubePlace.x, s.eyes.y + kCubePlace.y, s.eyes.z + kCubePlace.z});
    PrMatrix4 cube = prMatrix4Concat(&size, &turned);
    cube = prMatrix4Concat(&cube, &placed);
    uint32_t cleared = 0;       // the layers that a view has cleared
    for (uint8_t i = 0; i < target.viewCount; ++i) {
        const PrGpuView& view = target.views[i];
        PrMatrix4 seen = prMatrix4Concat(&cube, &frame.views[i].view);
        seen = prMatrix4Concat(&seen, &frame.views[i].projection);

        PrGpuLoad load = (cleared & 1u << view.layer) != 0 ? PrGpuLoad_Keep : PrGpuLoad_Clear;
        cleared |= 1u << view.layer;
        PrGpuPassDesc desc = prGpuPassDescColor(target.color, load, kSurroundings);
        desc.color[0].layer = view.layer;
        desc.depthStencil = PrGpuAttachment{.texture = target.depth, .layer = view.layer, .load = load};
        PrGpuPass* pass = prGpuPassBegin(commands, &desc);
        PrIRect v = view.viewport;
        prGpuPassSetViewport(pass, PrRect{float(v.left), float(v.top), float(v.right), float(v.bottom)}, 0, 1);
        prGpuPassSetScissor(pass, v);
        prGpuCommandsSetPipeline(commands, s.pipeline);
        prGpuCommandsSetPush(commands, &seen, sizeof(seen));
        prGpuPassDraw(pass, 36, 1, 0, 0);
        prGpuPassEnd(pass);
    }
}

// Draws the frame that the session began. A frame that cannot be drawn is ended without its present.
void drawFrame(Space& s, const PrSurfaceFrame& frame) {
    PrGpuSwapChainDesc desc{};
    PrGpuSwapChainFrame target{};
    PrGpuCommands* commands = nullptr;
    if (prGpuSwapChainEnsure(s.device, prSurfaceSessionSurface(s.session), &desc, &s.swapChain) != PrStatus_Ok ||
            prGpuSwapChainAcquire(s.swapChain, PrUVec2{}, &target) != PrStatus_Ok || !makePipeline(s, target) ||
            !prGpuCommandsBegin(s.device, nullptr, &commands)) {
        return;
    }
    PrGpuSubresources all{};
    prGpuCommandsTextureBarrier(commands, target.color, all, PrGpuAccessFlag_Discard, PrGpuAccessFlag_ColorAttachment);
    prGpuCommandsTextureBarrier(commands, target.depth, all, PrGpuAccessFlag_Discard,
        PrGpuAccessFlag_DepthStencilWrite);
    drawViews(s, commands, frame, target);
    prGpuCommandsTextureBarrier(commands, target.color, all, PrGpuAccessFlag_ColorAttachment, PrGpuAccessFlag_Present);
    prGpuSwapChainPresent(s.swapChain, commands);
    prGpuCommandsSubmit(commands);
}

} // namespace

void embedImmersiveRun(void* layerRenderer) {
    Space s{.start = prClockTimeNone()};
    s.clock = prClockCreate(PrClockBackend_Default);
    s.device = prGpuDeviceCreate(PrGpuBackend_Default, nullptr);
    PrSurfaceSessionDesc desc{.native = layerRenderer, .nearDistance = 0.1f, .farDistance = 100, .clock = s.clock};
    if (s.device != nullptr)
        prSurfaceSessionCreate(PrSurfaceSessionBackend_Default, &desc, &s.session);
    if (s.session == nullptr) {
        printError("embed_swiftui: the immersive space has no session to draw\n");
    } else {
        PrSurfaceFrame frame;
        while (prSurfaceSessionFrameBegin(s.session, &frame) == PrStatus_Ok) {
            if (prClockTimeIsNone(s.start)) {
                PrMatrix4 world = prMatrix4Identity();
                prMatrix4Invert(&frame.views[0].view, &world);
                s.eyes = PrVec3{world.m[0][3], world.m[1][3], world.m[2][3]};
                s.start = frame.time;
            }
            drawFrame(s, frame);
            prSurfaceSessionFrameEnd(s.session);
        }
    }
    prGpuSwapChainDestroy(s.swapChain);
    if (s.pipeline.id != 0)
        prGpuPipelineRelease(s.device, s.pipeline);
    prGpuShaderLibraryDestroy(s.library);
    prGpuDeviceDestroy(s.device);
    prSurfaceSessionDestroy(s.session);
    prClockDestroy(s.clock);
}
