// The CPU backend's constructor: an executor that runs plans on the CPU.

#include "pr/draw_cpu.h"

#include "draw/backends/cpu/src/draw_cpu_executor.h"

using namespace pr_impl;

PrStatus prDrawCpuCreate(PrGpuDevice* device, const PrDrawCpuOptions* PR_NULLABLE options,
        PrDrawExecutor* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (!prGpuDeviceHasNativeTarget(device, PrGpuNativeTargetKind_Pixels))
        return PrStatus_NotSupported;
    *out = drawCpuExecutorCreate(device, options != nullptr ? *options : PrDrawCpuOptions{});
    return PrStatus_Ok;
}
