// The GPU backend of lib/draw: an executor that runs plans (pr/draw_plan.h) on a lib/gpu device with shaders, as
// instances with analytic coverage in a few specializations of one shader, and filter steps as passes. It keeps what it
// derives from a segment, the segment's instances and records in device memory, under the segment's id, so a frame
// whose plan reuses its segments uploads and derives nothing for them.

#pragma once

#include "pr/base.h"
#include "pr/draw_renderer_backend.h"
#include "pr/gpu.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The executor's optimizations, each of which a reference flag turns off. A plan run with a flag renders the same
// pixels, within a level, at a greater cost. A test compares the two; a host never sets them.
enum {
    PrDrawGpuReferenceFlag_Order = 1u << 0,        // draws keep the plan's order: no runs of pipeline classes
    PrDrawGpuReferenceFlag_OwnTextures = 1u << 1,  // every surface takes a texture and a render pass of its own
    PrDrawGpuReferenceFlag_NoCache = 1u << 2,      // every prepare derives every segment's records anew
    PrDrawGpuReferenceFlag_Whole = 1u << 3,        // every draw is one instance over its box: no slabs
    PrDrawGpuReferenceFlag_Generic = 1u << 4,      // every draw is the generic program's, as before others compile
    PrDrawGpuReferenceFlag_Snapshots = 1u << 5,    // draws read the destination from snapshots: no target reads
};
typedef uint32_t PrDrawGpuReferenceFlags;

// Options of the GPU executor.
typedef struct PrDrawGpuOptions {
    PrDrawGpuReferenceFlags reference;
} PrDrawGpuOptions;

// Creates the GPU executor on `device`. A host passes it to prDrawRendererCreate, which owns it from then on; a test
// that compares executors on one plan drives it itself. Returns NotSupported if the device cannot run its shaders, and
// Lost if the device is lost. Null options mean no reference flags.
PrStatus prDrawGpuCreate(PrGpuDevice* device, const PrDrawGpuOptions* PR_NULLABLE options,
    PrDrawExecutor* PR_NULLABLE* PR_NONNULL out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
