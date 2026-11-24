// The deferred renderer's uniforms, which C++ fills and the renderer's shaders read. C++ and Slang compile this file
// and read the structure as it is written here (pr/render_records.h). A draw's push data is its content's
// (PrRenderDrawPush).

#pragma once

#include "pr/render_probe_records.h"
#include "pr/render_records.h"

#if defined(__cplusplus)
PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {
#endif

// Four handles, aligned to 16 bytes, as the shaders align a 4-vector: an array of them lies alike in C++ and in a
// constant buffer.
#if defined(__SLANG__)
typedef uint4 RenderGbufferHandles;
#else
struct RenderGbufferHandles {
    PR_RENDER_VEC4_ALIGN uint32_t x;
    uint32_t y;
    uint32_t z;
    uint32_t w;
};
#endif

// The uniforms of every draw of one pass of a view. A device with bindless reads the resources by the handles here.
struct RenderGbufferUniforms {
    PrRenderCameraRecord camera;            // the camera of the view, or an exposure of 1 for the shadow's
    PrRenderShadowRecord shadow;            // the light's view, which the shadow's map is drawn in
    PrRenderEnvironmentRecord environment;
    PrRenderBehindRecord behind;
    PrRenderProbeRecord probes;             // the frame's probe volume, or a record of none

    // The four rows of the matrix that maps the camera's clip space back to the world.
    PrRenderVec4 clipToWorld[4];

    // The G-buffer's targets, four to an element, by the index of the layout's field, which the lighting reads.
    RenderGbufferHandles targets[2];

    uint32_t materials;                     // the buffer of the renderer's materials' records
    uint32_t tables;                        // the texture that holds the tables of the shader set
    uint32_t _pad;
    float time;                             // the frame's time, in seconds

    uint32_t view;                          // the view that the pass draws: kPrRenderViewCamera or kPrRenderViewLight
    uint32_t depth;                         // the view's depth, which the lighting reads
    uint32_t show;                          // what the view's color shows (PrRenderGbufferShow)
    uint32_t showTarget;                    // the target that it shows

    // The ratio of each pixel's light of an area that reaches it (pr/render_ray_shadows.h), or none, and the texture
    // that the view shows for what its traced shadows are made from.
    uint32_t areaShadows;
    uint32_t shown;
    uint32_t _pad1;
    uint32_t _pad2;

    PrRenderClusterRecord clusters;         // the view's lights: the light set, and its clusters
};

#if defined(__cplusplus)
} // namespace pr_impl

PR_ASSUME_NONNULL_END
#endif
