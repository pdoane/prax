// The memory GPU backend: a device whose textures are texels in memory (PrGpuNativeTextureKind_Pixels), and which
// presents to no surface. An application that renders without a GPU, such as a test or a tool, draws into texels with
// native draws (prGpuPassNativeDraw). It can read its textures' texels in place (prGpuTextureNative), or wrap its own
// texels in textures (prGpuTextureAdopt).
//
// The device runs a command buffer's work when it is submitted, on the submitting thread, so every fence has completed
// by the time the call returns and no wait blocks. Passes load and clear their attachments, and the device runs no
// shaders. Textures have one sample, and use only uncompressed color formats with float or normalized components; there
// are no depth or stencil formats.

#pragma once

#include "pr/base.h"
#include "pr/gpu.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a device, as prGpuDeviceCreate does. Its creation always succeeds. Null `options` means the defaults, of
// which only the pool and the ready callback apply.
PrGpuDevice* prGpuMemoryCreate(const PrGpuDeviceOptions* PR_NULLABLE options);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
