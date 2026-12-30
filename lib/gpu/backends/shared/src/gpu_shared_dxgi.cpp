// What the Direct3D backends share through DXGI: formats, adapters, and swap chains.

#include "gpu/backends/shared/src/gpu_shared_dxgi.h"

#include "pr/alloc.h"
#include "pr/mem.h"
#include "pr/windows_string.h"

namespace pr_impl {

namespace {

template <typename T>
void release(T* PR_NULLABLE object) {
    if (object != nullptr)
        object->Release();
}

// ---------------------------------------------------------------------------------------------------------------------
// Swap chains

GpuDxgiSwapChain* dxgiOf(PrGpuSwapChain* swapChain) {
    return static_cast<GpuDxgiSwapChain*>(swapChain);
}

// Shows the swap chain over its window's client area, in a visual of its own. Returns false if DirectComposition
// refuses.
bool compose(GpuDxgiSwapChain* sc) {
    return SUCCEEDED(DCompositionCreateDevice(nullptr, IID_PPV_ARGS(&sc->composition))) &&
        SUCCEEDED(sc->composition->CreateTargetForHwnd(sc->window, TRUE, &sc->target)) &&
        SUCCEEDED(sc->composition->CreateVisual(&sc->visual)) && SUCCEEDED(sc->visual->SetContent(sc->swapChain)) &&
        SUCCEEDED(sc->target->SetRoot(sc->visual)) && SUCCEEDED(sc->composition->Commit());
}

// Releases the textures of the swap chain's buffers, once the device's work is done.
void releaseBuffers(GpuDxgiSwapChain* sc) {
    sc->device->waitIdleFn(sc->device);
    sc->functions->releaseBuffersFn(sc);
    sc->taken = false;
    sc->current = PrGpuTexture{};
}

// Releases the swap chain's objects that the device does not own: the waitable object, the composition, the displays'
// factory and the swap chain itself, and frees the swap chain.
void freeSwapChain(GpuDxgiSwapChain* sc) {
    if (sc->waitable != nullptr)
        CloseHandle(sc->waitable);
    release(sc->visual);
    release(sc->target);
    release(sc->composition);
    release(sc->displays);
    release(sc->swapChain);
    prMemoryFree(sc);
}

// Returns true if the system presents frames that tear (DXGI_FEATURE_PRESENT_ALLOW_TEARING).
bool tearingAllowed(IDXGIFactory6* factory) {
    BOOL allowed = FALSE;
    return SUCCEEDED(factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowed, sizeof(allowed))) && allowed;
}

// Returns the flags of a swap chain that presents in `sync`, which its buffers keep as they are resized.
UINT swapChainFlagsOf(PrGpuSwapChainSync sync) {
    return DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT |
        (sync == PrGpuSwapChainSync_Immediate ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
}

// Returns the area that two rectangles share, 0 where they do not meet.
LONG sharedArea(const RECT& a, const RECT& b) {
    LONG width = (a.right < b.right ? a.right : b.right) - (a.left > b.left ? a.left : b.left);
    LONG height = (a.bottom < b.bottom ? a.bottom : b.bottom) - (a.top > b.top ? a.top : b.top);
    return width > 0 && height > 0 ? width * height : 0;
}

// Keeps in `best` whichever of it and the adapter's outputs shares the most area with `bounds`, `area` being the area
// that `best` shares.
void keepLargestOutput(IDXGIAdapter1* adapter, const RECT& bounds, IDXGIOutput6* PR_NULLABLE* best, LONG* area) {
    IDXGIOutput* output = nullptr;
    for (UINT i = 0; adapter->EnumOutputs(i, &output) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_OUTPUT_DESC desc{};
        IDXGIOutput6* output6 = nullptr;
        if (SUCCEEDED(output->GetDesc(&desc)) && SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&output6)))) {
            LONG shared = sharedArea(bounds, desc.DesktopCoordinates);
            if (shared > *area) {
                release(*best);
                *best = output6;
                *area = shared;
            } else {
                release(output6);
            }
        }
        release(output);
    }
}

// Returns the output that shows the most of the window: among the outputs of the device's adapter, as DXGI's HDR sample
// finds it, or else among every adapter's, since a system with two GPUs can drive its displays from the other one.
// Returns null where no output shows any of the window.
IDXGIOutput6* PR_NULLABLE outputOf(IDXGIFactory6* factory, LUID adapter, HWND window) {
    RECT bounds{};
    GetWindowRect(window, &bounds);
    IDXGIOutput6* best = nullptr;
    LONG area = 0;
    IDXGIAdapter1* own = nullptr;
    if (SUCCEEDED(factory->EnumAdapterByLuid(adapter, IID_PPV_ARGS(&own)))) {
        keepLargestOutput(own, bounds, &best, &area);
        release(own);
    }
    IDXGIAdapter1* other = nullptr;
    for (UINT i = 0; best == nullptr && factory->EnumAdapters1(i, &other) != DXGI_ERROR_NOT_FOUND; ++i) {
        keepLargestOutput(other, bounds, &best, &area);
        release(other);
    }
    return best;
}

// Returns true if the output that shows the most of the window composes in HDR10, as one does where the display is in
// HDR mode. The output's color space says so; nothing else does.
bool outputTakesHdr10(IDXGIFactory6* factory, LUID adapter, HWND window) {
    IDXGIOutput6* output = outputOf(factory, adapter, window);
    DXGI_OUTPUT_DESC1 desc{};
    bool hdr10 = output != nullptr && SUCCEEDED(output->GetDesc1(&desc)) &&
        desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    release(output);
    return hdr10;
}

// Returns the format and the color space that a swap chain's intent wants for the window's display. HDR and wide gamut
// present HDR10 to a display in HDR mode, which shows it without conversion. Elsewhere Windows composes in sRGB, and
// they present 8-bit sRGB as SDR does, since nothing more would show. The window's output decides, so that a swap chain
// is made in the format that it presents from the start: Windows takes one made in 8-bit sRGB for an SDR game, and
// offers Auto HDR for it.
PrGpuSwapChainInfo infoFor(bool hdr, IDXGIFactory6* displays, LUID adapter, HWND window) {
    if (!hdr || !outputTakesHdr10(displays, adapter, window))
        return PrGpuSwapChainInfo{PrGpuFormat_Bgra8, PrColorSpace_Srgb};
    return PrGpuSwapChainInfo{PrGpuFormat_Rgb10A2, PrColorSpace_Rec2100Pq};
}

// Returns the DXGI color space of a swap chain's color space.
DXGI_COLOR_SPACE_TYPE colorSpaceOf(PrColorSpace space) {
    if (space == PrColorSpace_Rec2100Pq)
        return DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    return DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
}

// Makes the swap chain's buffers `info`'s format at `width` by `height`, and presents them in its color space. Every
// reference to the buffers is released first, as resizing them needs. Returns false if DXGI refuses the format.
bool takeInfo(GpuDxgiSwapChain* sc, PrGpuSwapChainInfo info, UINT width, UINT height) {
    if (sc->functions->lockContextFn != nullptr)
        sc->functions->lockContextFn(sc);
    bool resized = SUCCEEDED(sc->swapChain->ResizeBuffers(kGpuDxgiSwapChainBuffers, width, height,
        gpuDxgiFormat(info.format), swapChainFlagsOf(sc->sync)));
    if (sc->functions->unlockContextFn != nullptr)
        sc->functions->unlockContextFn(sc);
    if (!resized)
        return false;
    sc->swapChain->SetColorSpace1(colorSpaceOf(info.space));
    sc->info = info;
    return true;
}

// Returns what an HDR swap chain wants now, if the window moved to another display or the displays' modes changed since
// it chose, as when HDR is turned on or off; or else what it has.
PrGpuSwapChainInfo infoNow(GpuDxgiSwapChain* sc) {
    if (!sc->hdr)
        return sc->info;
    HMONITOR monitor = MonitorFromWindow(sc->window, MONITOR_DEFAULTTONEAREST);
    bool current = sc->displays->IsCurrent();
    if (monitor == sc->monitor && current)
        return sc->info;
    if (!current) {
        IDXGIFactory6* displays = nullptr;
        if (SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&displays)))) {
            release(sc->displays);
            sc->displays = displays;
        }
    }
    sc->monitor = monitor;
    return infoFor(true, sc->displays, sc->adapter, sc->window);
}

// The extent of the monitor that shows most of the window, in pixels.
PrUVec2 monitorExtent(HWND window) {
    MONITORINFO info{};
    info.cbSize = sizeof info;
    if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info))
        return PrUVec2{};
    return PrUVec2{
        uint32_t(info.rcMonitor.right - info.rcMonitor.left),
        uint32_t(info.rcMonitor.bottom - info.rcMonitor.top),
    };
}

void swapChainDestroy(PrGpuSwapChain* handle) {
    GpuDxgiSwapChain* sc = dxgiOf(handle);
    // DXGI lets a window have one swap chain at a time, so the swap chain is gone before this returns, and the window
    // can take another.
    releaseBuffers(sc);
    freeSwapChain(sc);
}

// The waitable object counts the frames that the swap chain can take, and each wait takes one, so a frame waits once.
void swapChainWait(PrGpuSwapChain* handle) {
    GpuDxgiSwapChain* sc = dxgiOf(handle);
    if (sc->waited)
        return;
    if (sc->waitable != nullptr)
        WaitForSingleObjectEx(sc->waitable, 1000, TRUE);
    sc->waited = true;
}

PrStatus swapChainAcquire(PrGpuSwapChain* handle, PrUVec2 extent, PrGpuSwapChainFrame* out) {
    GpuDxgiSwapChain* sc = dxgiOf(handle);
    if (gpuSharedSwapChainAcquireCapture(sc, extent, &out->color))
        return PrStatus_Ok;
    swapChainWait(sc);
    sc->waited = false;
    // Stretched buffers are the frame's extent. Anchored buffers grow, to the extent of the window's monitor at least,
    // so that a window dragged larger resizes them once.
    PrUVec2 capacity = extent;
    if (!sc->stretch) {
        capacity = sc->capacity;
        if (extent.x > capacity.x || extent.y > capacity.y) {
            capacity = monitorExtent(sc->window);
            capacity.x = capacity.x > extent.x ? capacity.x : extent.x;
            capacity.y = capacity.y > extent.y ? capacity.y : extent.y;
        }
    }
    // The format follows the window's display, and changes as the buffers' extent does.
    PrGpuSwapChainInfo info = infoNow(sc);
    bool reformat = info.format != sc->info.format || info.space != sc->info.space;
    if (capacity.x != sc->capacity.x || capacity.y != sc->capacity.y || !sc->taken || reformat) {
        // Resizing the buffers needs every reference to them released, and the work that uses them done.
        releaseBuffers(sc);
        bool resized = takeInfo(sc, reformat ? info : sc->info, capacity.x, capacity.y);
        if (resized)
            sc->capacity = capacity;
        sc->taken = sc->functions->takeBuffersFn(sc);
        if (!resized || !sc->taken)
            return PrStatus_InvalidState;
    }
    sc->current = sc->functions->frameFn(sc, extent);
    out->color = sc->current;
    return PrStatus_Ok;
}

void swapChainPresent(PrGpuSwapChain* handle, PrGpuCommands* commands) {
    GpuDxgiSwapChain* sc = dxgiOf(handle);
    if (gpuSharedSwapChainPresentCapture(sc, commands))
        return;
    if (sc->current.id == 0)
        return;
    sc->functions->presentFn(sc, commands);
    sc->current = PrGpuTexture{};
}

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

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Formats

DXGI_FORMAT gpuDxgiFormat(PrGpuFormat format) {
    switch (prGpuFormatStored(format)) {
        case PrGpuFormat_R8: return DXGI_FORMAT_R8_UNORM;
        case PrGpuFormat_Rg8: return DXGI_FORMAT_R8G8_UNORM;
        case PrGpuFormat_R16: return DXGI_FORMAT_R16_UNORM;
        case PrGpuFormat_Rg16: return DXGI_FORMAT_R16G16_UNORM;
        case PrGpuFormat_Rgba8: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case PrGpuFormat_Rgba8Srgb: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case PrGpuFormat_Bgra8: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case PrGpuFormat_Bgra8Srgb: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        case PrGpuFormat_Rgb10A2: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case PrGpuFormat_Rg11B10F: return DXGI_FORMAT_R11G11B10_FLOAT;
        case PrGpuFormat_R16F: return DXGI_FORMAT_R16_FLOAT;
        case PrGpuFormat_Rg16F: return DXGI_FORMAT_R16G16_FLOAT;
        case PrGpuFormat_Rgba16F: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case PrGpuFormat_R32F: return DXGI_FORMAT_R32_FLOAT;
        case PrGpuFormat_Rg32F: return DXGI_FORMAT_R32G32_FLOAT;
        case PrGpuFormat_Rgba32F: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case PrGpuFormat_R8Uint: return DXGI_FORMAT_R8_UINT;
        case PrGpuFormat_R16Uint: return DXGI_FORMAT_R16_UINT;
        case PrGpuFormat_R32Uint: return DXGI_FORMAT_R32_UINT;
        case PrGpuFormat_Rg32Uint: return DXGI_FORMAT_R32G32_UINT;
        case PrGpuFormat_Rgba32Uint: return DXGI_FORMAT_R32G32B32A32_UINT;
        case PrGpuFormat_D16: return DXGI_FORMAT_D16_UNORM;
        case PrGpuFormat_D32F: return DXGI_FORMAT_D32_FLOAT;
        case PrGpuFormat_D32FS8: return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        case PrGpuFormat_Bc1: return DXGI_FORMAT_BC1_UNORM;
        case PrGpuFormat_Bc1Srgb: return DXGI_FORMAT_BC1_UNORM_SRGB;
        case PrGpuFormat_Bc2: return DXGI_FORMAT_BC2_UNORM;
        case PrGpuFormat_Bc2Srgb: return DXGI_FORMAT_BC2_UNORM_SRGB;
        case PrGpuFormat_Bc3: return DXGI_FORMAT_BC3_UNORM;
        case PrGpuFormat_Bc3Srgb: return DXGI_FORMAT_BC3_UNORM_SRGB;
        case PrGpuFormat_Bc4: return DXGI_FORMAT_BC4_UNORM;
        case PrGpuFormat_Bc4Snorm: return DXGI_FORMAT_BC4_SNORM;
        case PrGpuFormat_Bc5: return DXGI_FORMAT_BC5_UNORM;
        case PrGpuFormat_Bc5Snorm: return DXGI_FORMAT_BC5_SNORM;
        case PrGpuFormat_Bc6HUfloat: return DXGI_FORMAT_BC6H_UF16;
        case PrGpuFormat_Bc6HSfloat: return DXGI_FORMAT_BC6H_SF16;
        case PrGpuFormat_Bc7: return DXGI_FORMAT_BC7_UNORM;
        case PrGpuFormat_Bc7Srgb: return DXGI_FORMAT_BC7_UNORM_SRGB;
        case PrGpuFormat_Gbr8Biplanar420: return DXGI_FORMAT_NV12;
        case PrGpuFormat_Gbr10Biplanar420: return DXGI_FORMAT_P010;
        case PrGpuFormat_Gbr16Biplanar420: return DXGI_FORMAT_P016;
        default: return DXGI_FORMAT_UNKNOWN;
    }
}

PrGpuFormat gpuDxgiFormatFromDxgi(DXGI_FORMAT format) {
    for (uint8_t f = 1; f < PrGpuFormat_Count; ++f) {
        if (gpuDxgiFormat(PrGpuFormat(f)) == format)
            return PrGpuFormat(f);
    }
    return PrGpuFormat_None;
}

bool gpuDxgiIsPlanar(DXGI_FORMAT format) {
    return format == DXGI_FORMAT_NV12 || format == DXGI_FORMAT_P010 || format == DXGI_FORMAT_P016;
}

DXGI_FORMAT gpuDxgiVertexFormat(PrGpuVertexFormat format) {
    switch (format) {
        case PrGpuVertexFormat_Float: return DXGI_FORMAT_R32_FLOAT;
        case PrGpuVertexFormat_Float2: return DXGI_FORMAT_R32G32_FLOAT;
        case PrGpuVertexFormat_Float3: return DXGI_FORMAT_R32G32B32_FLOAT;
        case PrGpuVertexFormat_Float4: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case PrGpuVertexFormat_Half2: return DXGI_FORMAT_R16G16_FLOAT;
        case PrGpuVertexFormat_Half4: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case PrGpuVertexFormat_Uint: return DXGI_FORMAT_R32_UINT;
        case PrGpuVertexFormat_Uint2: return DXGI_FORMAT_R32G32_UINT;
        case PrGpuVertexFormat_Uint3: return DXGI_FORMAT_R32G32B32_UINT;
        case PrGpuVertexFormat_Uint4: return DXGI_FORMAT_R32G32B32A32_UINT;
        case PrGpuVertexFormat_Sint: return DXGI_FORMAT_R32_SINT;
        case PrGpuVertexFormat_Sint2: return DXGI_FORMAT_R32G32_SINT;
        case PrGpuVertexFormat_Sint3: return DXGI_FORMAT_R32G32B32_SINT;
        case PrGpuVertexFormat_Sint4: return DXGI_FORMAT_R32G32B32A32_SINT;
        case PrGpuVertexFormat_Unorm8x4: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case PrGpuVertexFormat_Snorm8x4: return DXGI_FORMAT_R8G8B8A8_SNORM;
        case PrGpuVertexFormat_Uint8x4: return DXGI_FORMAT_R8G8B8A8_UINT;
        case PrGpuVertexFormat_Unorm16x2: return DXGI_FORMAT_R16G16_UNORM;
        case PrGpuVertexFormat_Unorm16x4: return DXGI_FORMAT_R16G16B16A16_UNORM;
        case PrGpuVertexFormat_Snorm16x2: return DXGI_FORMAT_R16G16_SNORM;
        case PrGpuVertexFormat_Snorm16x4: return DXGI_FORMAT_R16G16B16A16_SNORM;
        default: return DXGI_FORMAT_UNKNOWN;
    }
}

DXGI_FORMAT gpuDxgiResourceFormat(PrGpuFormat format, PrGpuTextureUsageFlags usage) {
    switch (format) {
        case PrGpuFormat_D16: return DXGI_FORMAT_R16_TYPELESS;
        case PrGpuFormat_D32F: return DXGI_FORMAT_R32_TYPELESS;
        case PrGpuFormat_D32FS8: return DXGI_FORMAT_R32G8X24_TYPELESS;
        case PrGpuFormat_Rgba8Srgb:
            return (usage & PrGpuTextureUsageFlag_Storage) ? DXGI_FORMAT_R8G8B8A8_TYPELESS : gpuDxgiFormat(format);
        case PrGpuFormat_Bgra8Srgb:
            return (usage & PrGpuTextureUsageFlag_Storage) ? DXGI_FORMAT_B8G8R8A8_TYPELESS : gpuDxgiFormat(format);
        default: return gpuDxgiFormat(format);
    }
}

DXGI_FORMAT gpuDxgiShaderFormat(PrGpuFormat format) {
    switch (format) {
        case PrGpuFormat_D16: return DXGI_FORMAT_R16_UNORM;
        case PrGpuFormat_D32F: return DXGI_FORMAT_R32_FLOAT;
        case PrGpuFormat_D32FS8: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        default: return gpuDxgiFormat(format);
    }
}

DXGI_FORMAT gpuDxgiStorageFormat(PrGpuFormat format) {
    switch (format) {
        case PrGpuFormat_Rgba8Srgb: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case PrGpuFormat_Bgra8Srgb: return DXGI_FORMAT_B8G8R8A8_UNORM;
        default: return gpuDxgiFormat(format);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Adapters

IDXGIAdapter1* PR_NULLABLE gpuDxgiNextAdapter(IDXGIFactory6* factory, PrGpuPreference preference, UINT* index) {
    bool lowPower = preference == PrGpuPreference_LowPower;
    DXGI_GPU_PREFERENCE order = lowPower ? DXGI_GPU_PREFERENCE_MINIMUM_POWER : DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE;
    IDXGIAdapter1* adapter = nullptr;
    while (factory->EnumAdapterByGpuPreference(*index, order, IID_PPV_ARGS(&adapter)) != DXGI_ERROR_NOT_FOUND) {
        ++*index;
        DXGI_ADAPTER_DESC1 desc{};
        if (adapter != nullptr && SUCCEEDED(adapter->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0)
            return adapter;
        release(adapter);
        adapter = nullptr;
    }
    return nullptr;
}

void gpuDxgiAdapterName(IDXGIFactory6* PR_NULLABLE factory, LUID luid, char* name, uint32_t size, PrStringView fallback) {
    IDXGIAdapter1* adapter = nullptr;
    DXGI_ADAPTER_DESC1 desc{};
    if (factory != nullptr && SUCCEEDED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter))))
        adapter->GetDesc1(&desc);
    release(adapter);
    uint32_t units = uint32_t(lstrlenW(desc.Description));
    uint32_t capacity = size - 1;
    uint32_t length = prWindowsNarrow(desc.Description, units, name, capacity);
    if (length == 0 || length > capacity) {
        length = uint32_t(fallback.size);
        length = length < capacity ? length : capacity;
        prMemCopy(name, fallback.data, length);
    }
    name[length] = 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// Swap chains

PrStatus gpuDxgiSwapChainCreate(GpuDxgiSwapChain* swapChain, PrGpuDevice* device, IDXGIFactory6* PR_NULLABLE factory,
        IUnknown* presenter, LUID adapter, const GpuDxgiSwapChainFunctions* functions, const PrSurface* surface,
        const PrGpuSwapChainDesc* desc) {
    if (surface->kind != PrSurfaceKind_Hwnd || factory == nullptr) {
        prMemoryFree(swapChain);
        return PrStatus_NotSupported;
    }
    HWND window = static_cast<HWND>(surface->handle);
    bool hdr = desc->intent != PrGpuSwapChainIntent_Sdr;
    const PrGpuSwapChainInfo info = infoFor(hdr, factory, adapter, window);
    RECT client{};
    GetClientRect(window, &client);
    DXGI_SWAP_CHAIN_DESC1 s{};
    s.Width = client.right > client.left ? UINT(client.right - client.left) : 8;
    s.Height = client.bottom > client.top ? UINT(client.bottom - client.top) : 8;
    s.Format = gpuDxgiFormat(info.format);
    s.SampleDesc.Count = 1;
    // The buffers are readable, so that a frame can be copied or read back.
    s.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT;
    s.BufferCount = kGpuDxgiSwapChainBuffers;
    s.Scaling = desc->anchor == PrGpuSwapChainAnchor_Stretch ? DXGI_SCALING_STRETCH : DXGI_SCALING_NONE;
    s.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    s.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    bool transparent = (desc->flags & PrGpuSwapChainFlag_Transparent) != 0;
    // A frame that tears needs the system's support, and a swap chain of its own window rather than one that a
    // composition shows. Without them, the newest frame replaces a frame that waits instead.
    PrGpuSwapChainSync sync = desc->sync;
    if (sync == PrGpuSwapChainSync_Immediate && (transparent || !tearingAllowed(factory)))
        sync = PrGpuSwapChainSync_Latest;
    s.Flags = swapChainFlagsOf(sync);
    IDXGISwapChain1* chain1 = nullptr;
    HRESULT created = E_FAIL;
    if (transparent) {
        // A swap chain for composition takes only stretched scaling, and its visual shows the buffers unscaled.
        s.Scaling = DXGI_SCALING_STRETCH;
        s.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        created = factory->CreateSwapChainForComposition(presenter, &s, nullptr, &chain1);
    } else {
        created = factory->CreateSwapChainForHwnd(presenter, window, &s, nullptr, nullptr, &chain1);
        if (SUCCEEDED(created))
            factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
    }
    IDXGISwapChain3* native = nullptr;
    if (SUCCEEDED(created)) {
        chain1->QueryInterface(IID_PPV_ARGS(&native));
        chain1->Release();
    }
    if (native == nullptr) {
        prMemoryFree(swapChain);
        return PrStatus_NotSupported;
    }
    native->SetMaximumFrameLatency(2);
    static_cast<PrGpuSwapChain&>(*swapChain) = kSwapChainFunctions;
    gpuSharedSwapChainInit(swapChain, device, surface, desc);
    swapChain->functions = functions;
    swapChain->info = info;
    swapChain->sync = sync;
    swapChain->swapChain = native;
    swapChain->window = window;
    swapChain->hdr = hdr;
    swapChain->adapter = adapter;
    factory->AddRef();
    swapChain->displays = factory;
    if (transparent && !compose(swapChain)) {
        freeSwapChain(swapChain);
        return PrStatus_NotSupported;
    }
    if (swapChain->hdr)
        swapChain->monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    native->SetColorSpace1(colorSpaceOf(info.space));
    swapChain->stretch = desc->anchor == PrGpuSwapChainAnchor_Stretch;
    swapChain->waitable = native->GetFrameLatencyWaitableObject();
    swapChain->capacity = PrUVec2{s.Width, s.Height};
    swapChain->taken = functions->takeBuffersFn(swapChain);
    if (!swapChain->taken) {
        functions->releaseBuffersFn(swapChain);
        freeSwapChain(swapChain);
        return PrStatus_Limit;
    }
    return PrStatus_Ok;
}

bool gpuDxgiPresent(const GpuDxgiSwapChain* swapChain) {
    // A sync interval of one waits for a vertical blank. With zero, the newest frame replaces a frame that waits, or
    // presents at once where tearing is allowed.
    const UINT interval = swapChain->sync == PrGpuSwapChainSync_Vsync ? 1 : 0;
    const UINT flags = swapChain->sync == PrGpuSwapChainSync_Immediate ? DXGI_PRESENT_ALLOW_TEARING : 0;
    HRESULT presented = swapChain->swapChain->Present(interval, flags);
    return presented != DXGI_ERROR_DEVICE_REMOVED && presented != DXGI_ERROR_DEVICE_RESET;
}

} // namespace pr_impl
