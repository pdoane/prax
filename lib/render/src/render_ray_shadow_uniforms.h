// The uniforms of the passes of traced shadows and of motion (render_shadow_trace.slang, render_shadow_denoise.slang),
// which C++ fills. C++ and Slang compile this file and read the structures as they are written here
// (pr/render_records.h). The passes run on a device with bindless alone, and read every resource by handle.

#pragma once

#include "pr/render_ray_records.h"
#include "pr/render_records.h"

#if defined(__cplusplus)
PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {
#endif

// What every pass reads of the view: the rows of the matrix that maps clip space to the world with the frame's jitter,
// the rows of the matrices that map the world to clip space without jitter in this frame and the frame before, the rows
// that give the distance along the camera's axis in this frame and the frame before, and the camera's position.
struct RenderShadowView {
    PrRenderVec4 clipToWorld[4];
    PrRenderVec4 current[4];
    PrRenderVec4 previous[4];
    PrRenderVec4 axis;
    PrRenderVec4 previousAxis;
    PrRenderVec4 position;

    // The jitter of the frame before minus this frame's, in pixels, and the view's extent.
    float jitterX;
    float jitterY;
    uint32_t width;
    uint32_t height;
};

// The uniforms of the trace of a view's shadows.
struct RenderShadowTraceUniforms {
    RenderShadowView view;
    PrRenderRayRecord rays;
    PrRenderClusterRecord clusters; // the view's lights

    uint32_t depth;                 // the view's reversed depth
    uint32_t samples;               // the storage handle of the samples that the pass writes
    uint32_t tables;                // the texture that holds the tables of the shader set
    uint32_t index;                 // the view's frame (PrRenderViewFrame::index)

    uint32_t seed;                  // the seed of every pixel's sequence
    uint32_t _pad0;
    uint32_t _pad1;
    uint32_t _pad2;
};

// The uniforms of the motion of a view whose surfaces did not move, and of the denoiser's passes, each of which reads
// the fields of its own.
struct RenderShadowUniforms {
    RenderShadowView view;
    uint32_t depth;                 // the view's reversed depth
    uint32_t motion;                // the view's motion, or the storage handle of what the motion pass writes
    uint32_t ids;                   // the numbers of the pixels' surfaces in the first channel, or none
    uint32_t samples;               // the trace's samples

    // The temporal pass's histories: the sums and the surfaces of the frame before, or none if they begin, and the
    // storage handles of those that it writes.
    uint32_t previous;
    uint32_t previousSurfaces;
    uint32_t next;
    uint32_t nextSurfaces;

    // An iteration of the spatial filter: this frame's surfaces, the sums that it filters, the storage handle of the
    // sums that it writes or of the ratio after the last iteration, the pixels between its taps, and whether it is the
    // last.
    uint32_t surfaces;
    uint32_t input;
    uint32_t output;
    uint32_t step;
    uint32_t last;

    float maxFrames;                // the most frames that a temporal sum weighs
    float clamp;                    // the deviations about the neighborhood's mean that a history keeps to
    float variance;                 // the factor of the deviation in the weight of a tap's difference of ratio
};

#if defined(__cplusplus)
} // namespace pr_impl

PR_ASSUME_NONNULL_END
#endif
