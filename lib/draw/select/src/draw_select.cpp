// The selector for lib/draw's renderers on a device.

#include "pr/draw_select.h"

#include "pr/draw_renderer_backend.h"

#if defined(PR_DRAW_HAS_CANVAS)
#include "pr/draw_canvas.h"
#endif
#if defined(PR_DRAW_HAS_CPU)
#include "pr/draw_cpu.h"
#endif
#if defined(PR_DRAW_HAS_GPU)
#include "pr/draw_gpu.h"
#endif

PrStatus prDrawRendererCreateForDevice(PrGpuDevice* device, const PrDrawRendererOptions* PR_NULLABLE options,
        PrDrawRenderer* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrDrawExecutor* executor = nullptr;
    PrStatus status = PrStatus_NotSupported;
    if (prGpuDeviceHasNativeTexture(device, PrGpuNativeTextureKind_Canvas)) {
#if defined(PR_DRAW_HAS_CANVAS)
        // The canvas executor rasterizes with a CPU renderer of the same options on the same device, where the build
        // includes the CPU executor.
        PrDrawRenderer* rasterizer = nullptr;
#if defined(PR_DRAW_HAS_CPU)
        PrDrawExecutor* cpu = nullptr;
        status = prDrawCpuCreate(device, nullptr, &cpu);
        if (status == PrStatus_Ok)
            status = prDrawRendererCreate(cpu, options, &rasterizer);
        if (status != PrStatus_Ok)
            return status;
#endif
        status = prDrawCanvasCreate(device, rasterizer, &executor);
#endif
    } else {
#if defined(PR_DRAW_HAS_GPU)
        status = prDrawGpuCreate(device, nullptr, &executor);
#endif
    }
    if (status != PrStatus_Ok)
        return status;
    return prDrawRendererCreate(executor, options, out);
}
