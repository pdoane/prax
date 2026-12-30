// The Canvas 2D GPU backend: a memory device whose textures' copies are canvases of a web page, and whose swap chains
// present to a page's canvas.

#include "pr/gpu_canvas2d.h"

#include "pr/alloc.h"
#include "pr/memory.h"
#include "pr/raw_string.h"
#include "pr/surface.h"

#include "gpu/backends/shared/src/gpu_shared_memory.h"

// The page's side of the backend (gpu_canvas2d.js). Texels are premultiplied, with rows `stride` bytes apart, in RGBA
// order, or in BGRA order if `bgra` is set.
extern "C" bool prGpuCanvas2dAvailable(void);
extern "C" uint32_t prGpuCanvas2dCreateCanvas(uint32_t width, uint32_t height);
extern "C" uint32_t prGpuCanvas2dAttach(const char* id, size_t idSize, bool alpha);
extern "C" uint32_t prGpuCanvas2dResize(uint32_t canvas, uint32_t width, uint32_t height);
extern "C" void prGpuCanvas2dDetach(uint32_t canvas);
extern "C" void prGpuCanvas2dRelease(uint32_t canvas);
extern "C" void prGpuCanvas2dClear(uint32_t canvas, float r, float g, float b, float a);
extern "C" void prGpuCanvas2dWrite(uint32_t canvas, const uint8_t* texels, size_t stride, uint32_t width,
    uint32_t height, bool bgra);
extern "C" void prGpuCanvas2dRead(uint32_t canvas, uint8_t* texels, size_t stride, uint32_t width, uint32_t height, bool bgra);

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// The textures' canvases

bool holds(PrGpuFormat format) {
    return format == PrGpuFormat_Rgba8 || format == PrGpuFormat_Bgra8;
}

uint32_t create(PrUVec2 extent) {
    return prGpuCanvas2dCreateCanvas(extent.x, extent.y);
}

void clear(uint32_t canvas, PrColor color, PrGpuFormat format) {
    if (format == PrGpuFormat_Bgra8)
        prGpuCanvas2dClear(canvas, color.b, color.g, color.r, color.a);
    else
        prGpuCanvas2dClear(canvas, color.r, color.g, color.b, color.a);
}

void write(uint32_t canvas, PrPixelView texels, PrGpuFormat format) {
    prGpuCanvas2dWrite(canvas, texels.data, texels.stride, texels.extent.x, texels.extent.y,
        format == PrGpuFormat_Bgra8);
}

void read(uint32_t canvas, PrPixels texels, PrGpuFormat format) {
    prGpuCanvas2dRead(canvas, texels.data, texels.stride, texels.extent.x, texels.extent.y,
        format == PrGpuFormat_Bgra8);
}

constexpr GpuMemoryMirror kCanvases{
    .targetKind = PrGpuNativeTargetKind_Canvas,
    .textureKind = PrGpuNativeTextureKind_Canvas,
    .holds = holds,
    .create = create,
    .destroy = prGpuCanvas2dRelease,
    .clear = clear,
    .write = write,
    .read = read,
};

// ---------------------------------------------------------------------------------------------------------------------
// Swap chains

// The functions of the device's swap chains, which their creation installs.
extern const PrGpuSwapChain kSwapChainFunctions;

// A swap chain: the page element's canvas (PrSurfaceKind_HtmlElement), and the texture backed by that canvas. The
// texture is recreated when the frame's extent changes. A transparent swap chain's canvas lets the page show through.
struct SwapChain : GpuSharedSwapChain {
    uint32_t canvas;            // the PrGpuCanvas of the element's canvas, owned by the swap chain
    PrGpuTexture texture;
};

// Brings the canvas up to date with what the frame drew, whether through the canvas or into the texels.
void present(void* PR_NULLABLE context) {
    SwapChain* s = static_cast<SwapChain*>(context);
    PrGpuNativeTexture canvas{};
    prGpuTextureNative(s->device, s->texture, PrGpuNativeTextureKind_Canvas, &canvas);
}

PrStatus swapChainCreate(PrGpuDevice* device, const PrSurface* surface, const PrGpuSwapChainDesc* desc,
        PrGpuSwapChain* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (surface->kind != PrSurfaceKind_HtmlElement)
        return PrStatus_NotSupported;
    PrStringView id = static_cast<const char*>(surface->handle);
    uint32_t canvas = prGpuCanvas2dAttach(id.data, id.size, (desc->flags & PrGpuSwapChainFlag_Transparent) != 0);
    if (canvas == 0)
        return PrStatus_NotSupported;
    SwapChain* s = allocZeroed<SwapChain>();
    static_cast<PrGpuSwapChain&>(*s) = kSwapChainFunctions;
    gpuSharedSwapChainInit(s, device, surface, desc);
    s->info = PrGpuSwapChainInfo{.format = PrGpuFormat_Rgba8, .space = PrColorSpace_Srgb};
    s->canvas = canvas;
    *out = s;
    return PrStatus_Ok;
}

void swapChainDestroy(PrGpuSwapChain* swapChain) {
    SwapChain* s = static_cast<SwapChain*>(swapChain);
    prGpuTextureRelease(s->device, s->texture);
    prGpuCanvas2dDetach(s->canvas);
    prMemoryFree(s);
}

// The page paces its frames with its animation frames, so the swap chain has nothing to wait for.
void swapChainWait(PrGpuSwapChain*) {}

PrStatus swapChainAcquire(PrGpuSwapChain* swapChain, PrUVec2 extent, PrGpuSwapChainFrame* out) {
    if (gpuSharedSwapChainAcquireCapture(static_cast<GpuSharedSwapChain*>(swapChain), extent, &out->color))
        return PrStatus_Ok;
    SwapChain* s = static_cast<SwapChain*>(swapChain);
    PrGpuDevice* device = s->device;
    if (s->texture.id != 0) {
        PrUVec2 held = prGpuTextureExtent(device, s->texture);
        if (held.x != extent.x || held.y != extent.y) {
            prGpuTextureRelease(device, s->texture);
            s->texture = PrGpuTexture{};
        }
    }
    if (s->texture.id == 0) {
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, extent,
            PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_Sampled);
        PrStatus status = prGpuTextureCreate(device, &desc, &s->texture);
        if (status != PrStatus_Ok)
            return status;
        // Sizing the page's canvas to the extent clears it, as the new texture's texels are clear.
        gpuMemoryAdoptMirror(device, s->texture, prGpuCanvas2dResize(s->canvas, extent.x, extent.y));
    }
    out->color = s->texture;
    return PrStatus_Ok;
}

void swapChainPresent(PrGpuSwapChain* swapChain, PrGpuCommands* commands) {
    if (gpuSharedSwapChainPresentCapture(static_cast<GpuSharedSwapChain*>(swapChain), commands))
        return;
    gpuMemoryRecordCall(commands, present, swapChain);
}

// The functions of the device's swap chains.
constexpr PrGpuSwapChain kSwapChainFunctions = {
    .deviceFn = gpuSharedSwapChainDevice,
    .infoFn = gpuSharedSwapChainInfo,
    .destroyFn = swapChainDestroy,
    .waitFn = swapChainWait,
    .acquireFn = swapChainAcquire,
    .presentFn = swapChainPresent,
    .requestCaptureFn = gpuSharedSwapChainRequestCapture,
    .cancelCaptureFn = gpuSharedSwapChainCancelCapture,
};

// Fails outside a web page, which has the canvases that the device draws into.
PrStatus initialize(GpuSharedDevice*) {
    return prGpuCanvas2dAvailable() ? PrStatus_Ok : PrStatus_NotSupported;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrGpuDevice* prGpuCanvas2dCreate(const PrGpuDeviceOptions* PR_NULLABLE options) {
    PrGpuDeviceOptions o = options != nullptr ? *options : prGpuDeviceOptionsDefault();
    GpuSharedDevice* device = static_cast<GpuSharedDevice*>(gpuMemoryCreate("canvas2d", &kCanvases, o.limits));
    device->swapChainCreateFn = swapChainCreate;
    device->initialize = initialize;
    gpuSharedDeviceStart(device, o.withheldFeatures, o.pool, o.ready, o.readyContext);
    return device;
}
