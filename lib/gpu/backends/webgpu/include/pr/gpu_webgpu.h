// The WebGPU GPU backend, on the WebGPU implementation of the page that runs the program.
//
// WebGPU has no bindless resources, so a device binds resources only to slots (PrGpuFeatureFlag_Bindless is never set),
// and rejects pipelines whose shaders access resources by handle. Push data and uniforms are passed as uniform buffers
// in the command buffer's stream. Barriers do nothing, because WebGPU synchronizes resource accesses itself.
//
// WGSL fixes some binding properties that pr/gpu.h leaves open. The JavaScript side keeps pr/gpu.h's guarantees despite
// them:
// - A float texture that a shader only reads with texel loads is bound as unfilterable, so that a depth texture can be
//   bound to it. A 32-bit float format is sampled with filtering only if the device supports "float32-filterable".
// - A write-only storage texture accepts any storable format: if the bound texture's format differs from the one that
//   the WGSL declares, the pipeline is recompiled for it.
// - A pipeline without a fragment shader can draw in a pass with color attachments, and writes none of them.
// - A copy between a buffer and a texture whose row stride is not a multiple of 256 bytes is done row by row. An upload
//   that covers only part of a 4-byte word is merged into that word on the GPU.
//
// The page creates devices asynchronously, and fences complete only between the page's tasks. A program that can
// suspend while it waits for the page, such as one linked with JSPI (-sJSPI), creates a device as the other backends
// do, on a pool job or during the call, and waiting on a fence returns once the fence completes. In any other program,
// a device becomes ready once the page's event loop finishes creating it, with or without a pool, and waiting on a
// fence returns immediately. The page's thread is the device's only thread.
//
// A swap chain presents in 8-bit sRGB to a page element, named by a surface of kind PrSurfaceKind_HtmlElement.

#pragma once

#include "pr/base.h"
#include "pr/gpu.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a device, as prGpuDeviceCreate does. Its creation fails with NotSupported if the page has no WebGPU or no
// adapter. Null `options` means the defaults, of which the pool and the ready callback apply.
PrGpuDevice* prGpuWebgpuCreate(const PrGpuDeviceOptions* PR_NULLABLE options);

// The calls of the page's side of the backend. prGpuWebgpuCreated gives `device` the page's id of its GPUDevice, or
// zero if the page made none, its limits, and the optional features of WebGPU that it has, as bits in the order that
// gpu_webgpu.js names them. prGpuWebgpuReached says that the device's work reached `fence`, and gives the seconds that
// the work of that fence took, or zero without timestamps. prGpuWebgpuLost says that the page lost the device, and
// prGpuWebgpuError that it reported a validation error.
void prGpuWebgpuCreated(void* device, uint32_t page, uint32_t maxTextureSize, uint32_t storageOffsetAlignment, uint32_t features);
void prGpuWebgpuReached(void* device, double fence, double seconds);
void prGpuWebgpuLost(void* device);
void prGpuWebgpuError(void* device);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
