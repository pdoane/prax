// The GPU backend's constructor.

#include "pr/draw_gpu.h"

#include "draw/backends/gpu/src/draw_gpu_executor.h"

using namespace pr_impl;

PrStatus prDrawGpuCreate(PrGpuDevice* device, const PrDrawGpuOptions* PR_NULLABLE options,
        PrDrawExecutor* PR_NULLABLE* PR_NONNULL out) {
    return drawGpuExecutorCreate(device, options, out);
}
