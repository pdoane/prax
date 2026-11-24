// The records of a probe volume (pr/render_probes.h) that its shaders read: the volume as a shaded point reads it, and
// the state of each probe. C, C++ and Slang compile this file and read each structure as it is written here, as
// pr/render_records.h's records are read.
//
// A volume's probes lie on a grid of `counts` points, `spacing` apart, from `origin`. Probe (x, y, z) has the index x +
// counts.x * (y + counts.y * z). Each probe has a map of its irradiance and a map of the moments of its depth, in
// octahedral layout (Cigolle et al., "A Survey of Efficient Representations for Independent Unit Vectors", JCGT 2014),
// each with a border of one texel that repeats the map's opposite edge, so that a bilinear read never mixes two probes
// (Majercik et al., "Dynamic Diffuse Global Illumination with Ray-Traced Irradiance Fields", JCGT 2019, section 3). The
// maps of every probe are tiles of two atlas textures: the probe of index i is in column i % columns and row i /
// columns of each.

#pragma once

#include "pr/render_records.h"

#if !defined(__SLANG__)
PR_ASSUME_NONNULL_BEGIN

// The records below, which C names without `struct` as the shaders do.
typedef struct PrRenderProbeRecord PrRenderProbeRecord;
typedef struct PrRenderProbeState PrRenderProbeState;
#endif

// The texels across a probe's map of irradiance and of depth, without the border (Majercik et al. 2019, section 3: 8 by
// 8 for irradiance and 16 by 16 for depth).
PR_RENDER_CONSTANT(kPrRenderProbeIrradianceTexels, 8)
PR_RENDER_CONSTANT(kPrRenderProbeDepthTexels, 16)

// The size in bytes of a probe's state.
PR_RENDER_CONSTANT(kPrRenderProbeStateBytes, 32)

// What a probe does, as its state records it (PrRenderProbeState::kind). A probe is new until its first updates have
// placed it and classified it. It is then off if it lies inside geometry, asleep if no surface lies near it, and awake
// otherwise (Majercik et al., "Scaling Probe-Based Real-Time Dynamic Global Illumination for Production", JCGT 2021,
// section 6). Only a probe that is new or awake traces rays, and only an awake probe lights a point.
PR_RENDER_CONSTANT(kPrRenderProbeNew, 0)
PR_RENDER_CONSTANT(kPrRenderProbeAwake, 1)
PR_RENDER_CONSTANT(kPrRenderProbeAsleep, 2)
PR_RENDER_CONSTANT(kPrRenderProbeOff, 3)

// The updates that place and classify a new probe (Majercik et al. 2021, section 5: five iterations).
PR_RENDER_CONSTANT(kPrRenderProbePlacingUpdates, 5)

// The ways a point's read of a volume weighs each probe (PrRenderProbeRecord::flags). Each is on unless its flag is
// set, so a record of zero flags reads the volume as the papers do. A test turns one off to measure what it does.
PR_RENDER_CONSTANT(kPrRenderProbeNoVisibility, 1)      // no weight by the moments of the depth
PR_RENDER_CONSTANT(kPrRenderProbeNoBackface, 2)        // no weight by the side of the point's plane
PR_RENDER_CONSTANT(kPrRenderProbeNoSpecular, 4)        // the specular light is the environment's, unoccluded

// A probe volume as a shaded point reads it (pr/render_probes.slang). A record whose counts are zero is no volume.
struct PrRenderProbeRecord {
    PrRenderVec4 origin;            // the position of probe (0, 0, 0) in the world, in xyz
    PrRenderVec4 spacing;           // the distance between probes along each axis, in xyz

    // The distance by which a point's read moves away from its surface, before it weighs the probes: the self-shadow
    // bias (Majercik et al. 2021, equation 2) without its direction, 0.75 times the smallest spacing times the volume's
    // bias.
    float bias;

    uint32_t _pad0;
    uint32_t flags;                 // kPrRenderProbeNoVisibility and the others
    uint32_t columns;               // the probes in a row of each atlas

    // The probes along each axis, or zero for no volume. They are three fields, not an array, since root data lays out
    // an array's elements 16 bytes apart (pr/gpu.slang).
    uint32_t countX;
    uint32_t countY;
    uint32_t countZ;
    uint32_t states;                // the handle of the buffer of the probes' states (PrRenderProbeState)

    // The handles of the atlases of irradiance and of the moments of depth, and of the sampler that reads them, which
    // filters linearly and clamps.
    uint32_t irradiance;
    uint32_t depth;
    uint32_t sampler;
    uint32_t rows;                  // the rows of probes in each atlas
};

// A probe's state: its offset from its place on the grid, which relocation moves it by (Majercik et al. 2021, section
// 5), its kind (kPrRenderProbeNew and the others), the number of times that it was updated since the volume began, and
// the residual of its last update.
//
// The residual is the change that the update's rays asked for, before the hysteresis: the sum of the luminance of the
// irradiance that the rays found over the map's texels, less the sum that the map held, over the sum that it held,
// clamped to [-1, 1]. It is 1 for a map that held no light and found some. Its mean over the probes is near zero once
// the volume has converged, since the noise of the rays averages out, and it is the share by which the volume's light
// is short of the light that its next bounce gives while the volume converges (prRenderProbeVolumeConvergence).
struct PrRenderProbeState {
    // The offset, as three fields: a shader that loads an array from a buffer keeps it in memory, not in registers.
    float offsetX;
    float offsetY;
    float offsetZ;
    uint32_t kind;
    uint32_t updates;
    float residual;
    uint32_t _pad0;
    uint32_t _pad1;
};

#if !defined(__SLANG__)
PR_STATIC_ASSERT(sizeof(PrRenderProbeRecord) % 16 == 0);
PR_STATIC_ASSERT(sizeof(PrRenderProbeState) == kPrRenderProbeStateBytes);

PR_ASSUME_NONNULL_END
#endif
