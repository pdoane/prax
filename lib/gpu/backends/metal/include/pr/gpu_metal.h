// The Metal GPU backend on Metal 3, the default Metal backend. pr/gpu_metal4.h provides the same interface on Metal 4.
//
// This header passes Metal objects as untyped pointers. Callers bridge them to their Objective-C types, such as
// `id<MTLDevice>`.
//
// An SDR swap chain holds Bgra8 in sRGB. An HDR swap chain holds Rgba16F in scRGB if the window's display has EDR
// headroom, and the layer then presents colors outside the sRGB gamut and brighter than SDR white. On a display without
// EDR headroom, an HDR swap chain falls back to SDR, whatever the display's gamut. A wide-gamut swap chain holds
// Rgba16F in scRGB without EDR if the display's gamut is wider than sRGB, and the layer then presents colors outside
// the sRGB gamut up to SDR white; otherwise it falls back to SDR. A swap chain tracks its window's display: each
// acquire on the main thread checks the display again.
//
// A device on Metal 3 has PrGpuFeatureFlag_Bindless, and all of its resources are in a single residency set attached to
// the device's queue. An application that submits its own command buffers that use the device's resources must add the
// set to its own queue (PrGpuNativeMetalDevice). A device without Metal 3, such as on the iOS simulator, or one created
// with PrGpuFeatureFlag_Bindless withheld, binds resources only to slots, which makes them resident in the encoders
// that bind them.

#pragma once

#include "pr/base.h"
#include "pr/gpu.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The Metal objects that a device is created over.
typedef struct PrGpuMetalOptions {
    void* PR_NULLABLE device;   // the application's id<MTLDevice>; null for the system's default
    void* PR_NULLABLE queue;    // the application's id<MTLCommandQueue> on the device; null to create one
    bool validation;            // labels objects for Metal's validation, which the environment turns on

    PrGpuFeatureFlags withheldFeatures;     // the features that the device goes without (PrGpuDeviceOptions)

    // The device's creation runs on `pool`, or during the call if it is null. `ready` is called once the creation is
    // done (PrGpuDeviceOptions).
    PrTaskPool* PR_NULLABLE pool;
    PrGpuDeviceReadyFn PR_NULLABLE ready;
    void* PR_NULLABLE readyContext;

    // The objects that the device holds at once (PrGpuDeviceOptions).
    PrGpuDeviceLimits limits;
} PrGpuMetalOptions;

// Returns the default options: the system's default device, with a queue of the device's own.
PrGpuMetalOptions prGpuMetalOptionsDefault(void);

// Creates a device over Metal, as prGpuDeviceCreate does. Once ready, the device retains the application's Metal device
// and queue. Null `options` means the defaults. Its creation fails with NotSupported if the system has no Metal device.
PrGpuDevice* prGpuMetalCreate(const PrGpuMetalOptions* PR_NULLABLE options);

// The device hands out its own objects and those of its textures and passes as Metal objects
// (PrGpuNativeDeviceKind_Metal). It adopts Metal textures, and accepts an application's Metal command buffer and pass.

// An application pass is an id<MTLRenderCommandEncoder> before its first draw (PrGpuPassDesc::native). The application
// ends the encoder after prGpuPassEnd.

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
