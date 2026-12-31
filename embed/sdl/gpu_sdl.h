// A device of lib/gpu's interface over SDL's GPU API, which an application writes to have lib/draw draw with the GPU
// layer that it already uses. It has what lib/draw's triangles renderer calls, and asserts on the rest.
//
// The application begins a command buffer of the device's, takes SDL's own from it to acquire its window's texture, and
// gives that texture to the device for the frame. The device presents nothing itself.

#pragma once

#include "pr/gpu.h"

#include <SDL3/SDL_gpu.h>

PR_ASSUME_NONNULL_BEGIN

// Creates a device of SDL's that runs Prax's shaders, or returns null, as SDL_CreateGPUDevice does.
SDL_GPUDevice* PR_NULLABLE gpuSdlDeviceCreate(void);

// Creates a device over `device`, which must outlive it.
PrGpuDevice* gpuSdlCreate(SDL_GPUDevice* device);

// Returns SDL's command buffer of `commands`.
SDL_GPUCommandBuffer* gpuSdlCommandBuffer(PrGpuCommands* commands);

// Returns a render target over `texture`, which SDL keeps, for the caller to release.
PrGpuTexture gpuSdlTextureOf(PrGpuDevice* device, SDL_GPUTexture* texture, PrGpuFormat format, PrUVec2 extent);

// Returns lib/gpu's name for a format of SDL's, or None if the device does not draw to it.
PrGpuFormat gpuSdlFormatFrom(SDL_GPUTextureFormat format);

PR_ASSUME_NONNULL_END
