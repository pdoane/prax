// The CPU backend of lib/draw: an executor that runs plans (pr/draw_plan.h) on the CPU, on a memory device
// (PrGpuNativeTargetKind_Pixels), drawing straight into the texels of the frame's pass with a native draw
// (prGpuPassNativeDraw).

#pragma once

#include "pr/base.h"
#include "pr/draw_renderer_backend.h"
#include "pr/gpu.h"
#include "pr/status.h"
#include "pr/task.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// How the CPU executor computes pixels.
typedef struct PrDrawCpuOptions {
    // The threads that draw a pass's bands of rows and a step's rows, which outlive the renderer. Without a pool, the
    // thread that renders draws alone.
    PrTaskPool* PR_NULLABLE pool;
} PrDrawCpuOptions;

// Creates the CPU executor on `device`, which keeps its texels in memory, as a memory device does. A host passes it to
// prDrawRendererCreate, which owns it from then on; a test that compares executors on one plan drives it itself.
// Returns NotSupported for a device that does not keep its texels in memory. Null options mean the defaults.
PrStatus prDrawCpuCreate(PrGpuDevice* device, const PrDrawCpuOptions* PR_NULLABLE options,
    PrDrawExecutor* PR_NULLABLE* PR_NONNULL out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
