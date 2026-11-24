// The uniforms of a probe volume's passes (pr/render_probes.h), which C++ fills and the passes' shaders read: the trace
// of the probes' rays, the blend of what they found into the atlases, and the placing of the probes. C++ and Slang
// compile this file and read the structure as it is written here (pr/render_records.h).
//
// Every pass reaches its resources by handle, on a device with bindless.

#pragma once

#include "pr/render_probe_records.h"
#include "pr/render_ray_records.h"
#include "pr/render_records.h"

#if defined(__cplusplus)
PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {
#endif

// The distance that a ray stores when it meets no surface (RenderProbeUniforms::rays).
PR_RENDER_CONSTANT_U32(kRenderProbeMissBits, 0x7f7fffffu)

// The offset in bytes of PrRenderProbeState::residual, which the blend of the irradiance writes alone.
PR_RENDER_CONSTANT(kRenderProbeResidualOffset, 20)

// The uniforms of a frame's passes of one volume.
//
// The frame updates `budget` probes in order of their indices, from `first`, wrapping at the volume's end. Each traces
// `rayCount` rays, whose directions are a spherical Fibonacci set (Marques et al., "Spherical Fibonacci Point Sets for
// Illumination Integrals", 2013) turned by `turn`, a rotation chosen at random for each frame. The buffer `rays` holds
// a float4 for each ray, by the probe's place in the frame's budget and then the ray: the radiance that arrives along
// the ray in xyz, and in w the distance to what the ray met. The distance is negative for a back face, and the largest
// float (kRenderProbeMissBits) for a ray that met nothing.
struct RenderProbeUniforms {
    PrRenderProbeRecord volume;
    PrRenderVec4 turn[3];                   // the rows of the rotation of the rays' directions
    PrRenderCameraRecord camera;            // a camera whose exposure is the frame's, for emission in a view's unit
    PrRenderShadowRecord shadow;            // a shadow of no light: the trace casts its own shadow rays
    PrRenderEnvironmentRecord environment;
    PrRenderBehindRecord behind;            // none
    PrRenderClusterRecord clusters;         // the light set, without clusters
    PrRenderRayRecord rays;

    uint32_t materials;                     // the buffer of the renderer's materials' records
    uint32_t tables;                        // the texture that holds the tables of the shader set
    float time;                             // the frame's time, in seconds
    uint32_t mask;                          // the visibility bits of the instances that the rays see

    uint32_t first;                         // the first probe of the frame's budget
    uint32_t budget;                        // the probes that the frame updates
    uint32_t rayCount;                      // the rays of each probe
    uint32_t rayBuffer;                     // the storage handle of the rays' buffer

    uint32_t irradianceStorage;             // the storage handles of the atlases and the probes' states
    uint32_t depthStorage;
    uint32_t statesStorage;
    float hysteresis;                       // the weight of a map's old value in a blend

    float sharpness;                        // the exponent of the cosine that weighs a ray's depth
    float maxDistance;                      // the longest that a ray's depth is taken to be
    float backfaceRatio;                    // the share of back faces above which a probe is inside geometry
    float nearDistance;                     // the distance to a surface below which a probe is awake

    uint32_t options;                       // kRenderProbeRelocate and the others

    // The volume's updates before this one, which seeds the random numbers of the trace's samples of lights.
    uint32_t update;

    uint32_t measureStorage;                // the storage handle of the texture of the convergence's measure
    uint32_t _pad0;
};

// The options of the passes (RenderProbeUniforms::options).
PR_RENDER_CONSTANT(kRenderProbeRelocate, 1u << 0)        // move each new probe out of geometry
PR_RENDER_CONSTANT(kRenderProbeClassify, 1u << 1)        // put a probe to sleep, or turn it off
PR_RENDER_CONSTANT(kRenderProbeFastConvergence, 1u << 2) // lower a texel's hysteresis where its light changed much

#if defined(__cplusplus)
} // namespace pr_impl

PR_ASSUME_NONNULL_END
#endif
