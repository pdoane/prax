// What the Direct3D backends share through DXGI: formats, adapters, and swap chains.
//
// A swap chain is DXGI's flip model swap chain of a window, which a backend creates over its device or its queue. The
// shared code owns its lifecycle and its policy: the format and the color space that its intent wants for the window's
// display, which it follows as the window moves and the displays' modes change, the extent of its buffers, tearing, the
// frame latency's waitable object, composition for a transparent swap chain, and its presents. It calls the backend for
// what the backend's objects hold: the textures of the buffers, and the queue of presents of a command buffer.
//
// COM objects are held as raw pointers and released by hand, because the structures that hold them run no constructors.

#pragma once

#include "pr/base.h"
#include "pr/gpu.h"
#include "pr/mutex.h"

#include "gpu/backends/shared/src/gpu_shared_device.h"

// windows.h without its min and max macros, and without the parts that the backends do not use.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dcomp.h>
#include <dxgi1_6.h>

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// ---------------------------------------------------------------------------------------------------------------------
// Formats

// Returns the DXGI format of a texture format, or UNKNOWN if DXGI has none, and the texture format of a DXGI format, or
// None.
DXGI_FORMAT gpuDxgiFormat(PrGpuFormat format);
PrGpuFormat gpuDxgiFormatFromDxgi(DXGI_FORMAT format);

// Returns true for a format of more than one plane: the biplanar Y'CbCr of NV12, P010 and P016, which a resource holds
// whole, and which views read a plane at a time.
bool gpuDxgiIsPlanar(DXGI_FORMAT format);

// Returns the DXGI format of a vertex attribute's format, or UNKNOWN.
DXGI_FORMAT gpuDxgiVertexFormat(PrGpuVertexFormat format);

// Returns the format of a texture's resource: typeless for depth, which shader resource views read in a color format,
// and for sRGB that shaders write, whose unordered access views take the linear format.
DXGI_FORMAT gpuDxgiResourceFormat(PrGpuFormat format, PrGpuTextureUsageFlags usage);

// Returns the format in which shaders read a texture.
DXGI_FORMAT gpuDxgiShaderFormat(PrGpuFormat format);

// Returns the format in which shaders write a texture, which no sRGB format is.
DXGI_FORMAT gpuDxgiStorageFormat(PrGpuFormat format);

// ---------------------------------------------------------------------------------------------------------------------
// Adapters

// Returns the first hardware adapter, in the order of `preference`, at `*index` or after it, and sets `*index` past it.
// Returns null once there is none.
IDXGIAdapter1* PR_NULLABLE gpuDxgiNextAdapter(IDXGIFactory6* factory, PrGpuPreference preference, UINT* index);

// Writes the name of the adapter of `luid`, in UTF-8 with a terminating zero, into the `size` bytes at `name`, or
// `fallback` if the factory is null, has no such adapter, or its name does not fit.
void gpuDxgiAdapterName(IDXGIFactory6* PR_NULLABLE factory, LUID luid, char* name, uint32_t size, PrStringView fallback);

// ---------------------------------------------------------------------------------------------------------------------
// Swap chains

// The buffers of a swap chain. Three let a frame record while one shows and one waits to.
constexpr uint32_t kGpuDxgiSwapChainBuffers = 3;

struct GpuDxgiSwapChain;

// The backend's functions that a swap chain calls.
struct GpuDxgiSwapChainFunctions {
    // Makes textures of the swap chain's buffers, of its `info.format` at its `capacity`. Returns false if the device
    // has no room for one, and the swap chain releases them before it takes them again.
    bool (*takeBuffersFn)(GpuDxgiSwapChain* swapChain);

    // Releases the textures of the swap chain's buffers, whose work is done, and every reference to the buffers that
    // the device holds, as resizing the buffers needs. A buffer without a texture is skipped.
    void (*releaseBuffersFn)(GpuDxgiSwapChain* swapChain);

    // Resizing the buffers uses the immediate context of Direct3D 11, whose backend holds its lock around it. Null for
    // a backend without one.
    void (*PR_NULLABLE lockContextFn)(GpuDxgiSwapChain* swapChain);
    void (*PR_NULLABLE unlockContextFn)(GpuDxgiSwapChain* swapChain);

    // Returns the texture of the buffer that the next frame draws into, which takes `extent` as its own.
    PrGpuTexture (*frameFn)(GpuDxgiSwapChain* swapChain, PrUVec2 extent);

    // Presents the swap chain with gpuDxgiPresent after the command buffer's work.
    void (*presentFn)(GpuDxgiSwapChain* swapChain, PrGpuCommands* commands);
};

// DXGI presents a swap chain's whole buffers. Anchored at the top left, unscaled, the buffers are at least as large as
// the frames, which draw at their top left, and the window cuts them off at its edges. The buffers only grow, so that a
// resize within them waits for no work and allocates nothing. Stretched, the buffers are the frame's extent, which DXGI
// scales to the window, and each resize resizes them.
struct GpuDxgiSwapChain : GpuSharedSwapChain {
    const GpuDxgiSwapChainFunctions* functions;
    IDXGISwapChain3* swapChain;             // held
    HWND window;
    bool hdr;                               // PrGpuSwapChainIntent_Hdr or WideGamut, which present alike
    LUID adapter;                           // the adapter of the device, whose outputs decide the format first
    HMONITOR PR_NULLABLE monitor;           // the display that the format was chosen for
    IDXGIFactory6* displays;                // held; reads the displays' modes, and is made again when they change
    HANDLE PR_NULLABLE waitable;
    bool waited;                            // the swap chain was waited on for the next frame
    bool stretch;                           // PrGpuSwapChainAnchor_Stretch
    bool taken;                             // the buffers have textures
    PrUVec2 capacity;                       // the buffers' extent
    PrGpuTexture current;                   // the buffer of the acquired frame

    // A transparent swap chain presents premultiplied alpha, which only a swap chain for composition can. A visual of
    // DirectComposition shows it over the window's client area, unscaled at the top left. Each is held, or null.
    IDCompositionDevice* PR_NULLABLE composition;
    IDCompositionTarget* PR_NULLABLE target;
    IDCompositionVisual* PR_NULLABLE visual;
};

// Creates the swap chain of `device` for `surface`, a window, in `swapChain`, which the backend allocated zeroed with
// prMemoryAlloc, as large as its own structure. `presenter` is what DXGI creates the swap chain over: the device of
// Direct3D 11, or the queue of Direct3D 12. `adapter` is the device's adapter. The swap chain is made in the format and
// the color space that its intent wants for the window's display. Installs the swap chain's functions and takes its
// buffers. Returns NotSupported if the surface is not a window or DXGI refuses, and Limit if the device has no room for
// the buffers' textures; then frees `swapChain`.
PrStatus gpuDxgiSwapChainCreate(GpuDxgiSwapChain* swapChain, PrGpuDevice* device, IDXGIFactory6* PR_NULLABLE factory,
    IUnknown* presenter, LUID adapter, const GpuDxgiSwapChainFunctions* functions, const PrSurface* surface,
    const PrGpuSwapChainDesc* desc);

// Presents the swap chain's frame, once the work before it is done. Returns false if DXGI reports the device removed or
// reset.
bool gpuDxgiPresent(const GpuDxgiSwapChain* swapChain);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
