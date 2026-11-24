// The path tracer's uniforms, which C++ fills and its shaders read. C++ and Slang compile this file and read the
// structure as it is written here (pr/render_records.h).

#pragma once

#include "pr/render_ray_records.h"
#include "pr/render_records.h"

#if defined(__cplusplus)
PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {
#endif

// The estimators of the light of a source that the tracer both samples and meets, as PrRenderPathtraceEstimator numbers
// them.
PR_RENDER_CONSTANT(kRenderPathtraceCombined, 0)
PR_RENDER_CONSTANT(kRenderPathtraceSamples, 1)
PR_RENDER_CONSTANT(kRenderPathtraceRays, 2)

// The uniforms of a view's pass. The pass reads every resource by the handles here: the path tracer runs on a device
// with bindless alone.
struct RenderPathtraceUniforms {
    PrRenderCameraRecord camera;
    PrRenderShadowRecord shadow;            // a shadow of no light: the tracer traces the shadows that it shows
    PrRenderEnvironmentRecord environment;
    PrRenderRayRecord rays;

    uint32_t materials;                     // the buffer of the renderer's materials' records
    uint32_t tables;                        // the texture that holds the tables of the shader set
    float time;                             // the frame's time, in seconds
    uint32_t mask;                          // the visibility bits of the instances that the view's rays see

    uint32_t lights;                        // the buffer of the light set's records
    uint32_t lightCount;
    uint32_t color;                         // the storage handle of the view's color
    uint32_t accumulation;                  // the storage handle of the buffer of the view's sums of samples

    uint32_t sample;                        // the samples of each pixel that the accumulation holds
    uint32_t samples;                       // the samples of each pixel that the pass adds
    uint32_t seed;                          // the seed of every pixel's sequence
    uint32_t maxBounces;                    // the most surfaces that a path scatters off

    float clamp;                            // the largest luminance of a sample past the camera's ray, or 0 for none
    float lensRadius;                       // in the world's units, or 0 for a pinhole
    float focusDistance;                    // along the camera's axis, in the world's units
    uint32_t rouletteBounces;               // the bounces after which Russian roulette may end a path

    uint32_t width;                         // the view's extent
    uint32_t height;
    uint32_t drawCount;                     // the ray scene's draws
    uint32_t triangleCount;                 // the triangles of the ray scene's draws

    // The storage handles of the emitters' buffers (render_pathtrace_trace.slang, "Emitters"): the first triangle of
    // each draw, each triangle's power, the sums of each block of triangles, and the emitters' header and list.
    uint32_t emitterFirsts;
    uint32_t emitterPowers;
    uint32_t emitterBlocks;
    uint32_t emitters;

    uint32_t estimator;                     // a PrRenderPathtraceEstimator
    uint32_t _pad0;
    uint32_t _pad1;
    uint32_t _pad2;
};

#if defined(__cplusplus)
} // namespace pr_impl

PR_ASSUME_NONNULL_END
#endif
