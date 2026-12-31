// The Direct3D 12 GPU backend, on shader model 6.6's descriptor heaps and enhanced barriers.
//
// The native objects cross this header as untyped pointers. A caller casts them to their D3D12 types, such as
// `ID3D12Device*`.
//
// A swap chain for SDR holds Bgra8 in sRGB. One for HDR or wide gamut holds HDR10, Rgb10A2 in Rec2100Pq, where the
// window's display is in HDR mode, and otherwise what SDR holds, since Windows composes in sRGB. It is made in that
// format, so that Windows never takes an HDR application for an SDR game. A swap chain follows its window's display:
// each acquire checks it again.
//
// Shaders reach every resource through the device's two shader-visible descriptor heaps, which the device binds on
// every command list that it records into, its own and the application's, as it begins. An application that draws with
// heaps of its own after the device's work binds them again, and a pass of the application's has the device's heaps
// bound. The slots are parameters of the device's root signature: Buffer and RwBuffer slots are root descriptors, and
// Texture slots, their samplers and RwTexture slots are tables of descriptors that the device writes into the heaps
// past the handles.
//
// Copies between buffers and textures lay out rows at multiples of 256 bytes, and start at a multiple of 512 bytes into
// the buffer, as D3D12 requires.

#pragma once

#include "pr/base.h"
#include "pr/gpu.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The D3D12 objects that a device is created over.
typedef struct PrGpuD3d12Options {
    void* PR_NULLABLE device;   // the application's ID3D12Device; null for one that the backend creates
    void* PR_NULLABLE queue;    // the application's direct ID3D12CommandQueue on the device; null to create one

    // Picks an adapter for a device that the backend creates, by its index in the system's order of `preference`. -1
    // picks the first that has what the backend needs.
    int32_t adapter;
    PrGpuPreference preference;
    PrGpuFeatureFlags withheldFeatures;     // the features that the device goes without (PrGpuDeviceOptions)

    // Turns on the debug layer for a device that the backend creates, and writes the layer's errors and warnings to the
    // standard error. The layer must be installed, as Windows' Graphics Tools install it. Without it the device is
    // created as if the option were off.
    bool validation;

    // The device's creation runs on `pool`, or during the call if it is null. `ready` is called once the creation is
    // done (PrGpuDeviceOptions).
    PrTaskPool* PR_NULLABLE pool;
    PrGpuDeviceReadyFn PR_NULLABLE ready;
    void* PR_NULLABLE readyContext;

    // The objects that the device holds at once (PrGpuDeviceOptions).
    PrGpuDeviceLimits limits;
} PrGpuD3d12Options;

// Returns the default options: a device on the system's high-performance adapter, with a queue of the device's own,
// without the debug layer. The environment variable PR_D3D12_DEBUG overrides that: 1 turns the layer on, and 0 turns it
// off. prGpuDeviceCreate turns the layer on where its options ask for validation. PR_D3D12_ADAPTER picks an adapter by
// its index.
PrGpuD3d12Options prGpuD3d12OptionsDefault(void);

// Creates a device over D3D12, as prGpuDeviceCreate does. Once ready, the device holds a reference to the application's
// device and queue. Null `options` means the defaults. Its creation fails with NotSupported if the system has no
// adapter with shader model 6.6, resource binding tier 3 and enhanced barriers.
PrGpuDevice* prGpuD3d12Create(const PrGpuD3d12Options* PR_NULLABLE options);

// The device hands out its own objects and those of its textures and passes as Direct3D 12 objects
// (PrGpuNativeDeviceKind_D3d12). It adopts Direct3D 12 textures, and accepts an application's Direct3D 12 command list
// and pass. An adopted texture's resource flags must allow the usage in its description.

// An application pass is the command list that the commands record into, with the pass's render targets already set
// (PrGpuPassDesc::native).

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
