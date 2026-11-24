// The debug renderer's uniforms, which C++ fills and its shaders read. C++ and Slang compile this file and read the
// structure as it is written here (pr/render_records.h).

#pragma once

#include "pr/render_probe_records.h"
#include "pr/render_ray_records.h"
#include "pr/render_records.h"

#if defined(__cplusplus)
PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {
#endif

// The slots of the occlusion's pipeline on a device without bindless, the debug renderer's only pipeline that compiles
// for slots. Each kind is numbered densely from zero.
//
// The Buffer slot: the scene in buffers (pr/render_rays.slang).
#define PR_RENDER_SLOT_RAYS 0

// The RwTexture slots: the view's color and its accumulation.
#define RENDER_TRACE_SLOT_COLOR 0
#define RENDER_TRACE_SLOT_ACCUMULATION 1

// The uniforms of a view's pass. A device with bindless reads the resources by the handles here.
struct RenderTraceUniforms {
    PrRenderCameraRecord camera;
    PrRenderShadowRecord shadow;            // a shadow of no light: the shading traces the shadow it shows
    PrRenderEnvironmentRecord environment;
    PrRenderBehindRecord behind;            // none
    PrRenderProbeRecord probes;             // the frame's probe volume, or a record of none
    PrRenderClusterRecord clusters;         // the light set, without clusters
    PrRenderRayRecord rays;

    uint32_t materials;                     // the buffer of the renderer's materials' records
    uint32_t tables;                        // the texture that holds the tables of the shader set
    float time;                             // the frame's time, in seconds
    uint32_t mask;                          // the visibility bits of the instances that the view's rays see

    uint32_t color;                         // the storage handle of the view's color
    uint32_t accumulation;                  // the storage handle of the view's accumulation, in Occlusion
    uint32_t shadowLight;                   // the light whose shadow a ray traces, or kPrRenderNoLight
    uint32_t sample;                        // the frames that the accumulation holds

    float radius;                           // the distance within which a ray of Occlusion is occluded
    uint32_t samples;                       // the rays of Occlusion that a pixel traces in the frame
    uint32_t width;                         // the view's extent
    uint32_t height;
};

#if defined(__cplusplus)
} // namespace pr_impl

PR_ASSUME_NONNULL_END
#endif
