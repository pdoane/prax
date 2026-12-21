// The GPU executor's construction (pr/draw_gpu.h).

#pragma once

#include "pr/base.h"
#include "pr/draw_gpu.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Creates the executor, as prDrawGpuCreate does.
PrStatus drawGpuExecutorCreate(PrGpuDevice* device, const PrDrawGpuOptions* PR_NULLABLE options,
    PrDrawExecutor* PR_NULLABLE* PR_NONNULL out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
