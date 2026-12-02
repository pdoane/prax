// The memory GPU backend: a memory device (PrGpuNativeKind_Pixels), which presents to no surface. An application that
// renders without a GPU, such as a test or a tool, draws into texels natively (prGpuPassNativeDraw). It reads its
// textures' texels in place (prGpuTextureNative), or creates textures over its own texels
// (prGpuTextureCreateOverPixels).
//
// The device runs a command buffer's work when it is submitted, on the thread that submits it, so every fence is
// reached by then and no wait blocks. Passes load and clear their color attachments. The device runs no shaders: it
// takes shader libraries of any target and makes their pipelines, binds anything to any slot, and its draws and
// dispatches do nothing, so that code above lib/gpu runs on it whole. It has the features that only shaders use,
// bindless among them unless the options ask for slots only (PrGpuDeviceOptions::slotsOnly). Textures have one sample,
// and are of the uncompressed color formats with float and normalized components, of those with 32-bit integers, or of
// the depth and stencil formats, whose texels no pass changes.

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
