// The selector for lib/draw's renderers on a device: it creates the renderer that runs the device's executor. Only
// programs link it, because a library never creates a backend.
//
// The device decides the executor, so the environment chooses none, and no executor stands in for another. A program
// that rasterizes in memory, such as one that writes documents or reads pixels back on a memory device, creates the CPU
// executor itself (pr/draw_cpu.h) with its own options, so only such a program links it.

#pragma once

#include "pr/base.h"
#include "pr/draw_renderer.h"
#include "pr/gpu.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a renderer on `device`, which must outlive it, that runs the device's executor: the Canvas 2D executor on a
// device whose textures are a web page's canvases, rasterizing what the context cannot draw with the CPU executor on
// the same device where the build includes it, and the GPU executor on any other device. Null options mean the
// defaults. Returns NotSupported if the build does not include the device's executor or the device cannot run it, as a
// memory device cannot run the GPU executor, and Lost if the device is lost. On failure, `*out` is null.
PrStatus prDrawRendererCreateForDevice(PrGpuDevice* device, const PrDrawRendererOptions* PR_NULLABLE options,
    PrDrawRenderer* PR_NULLABLE* PR_NONNULL out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
