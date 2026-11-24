// Traced shadows of the lights of an area: the passes that a frame renderer adds to shadow the lights that it shades
// analytically, by linearly transformed cosines, without a shadow. The method is the ratio estimator of Heitz, Hill and
// McGuire, "Combining Analytic Direct Illumination and Stochastic Shadows" (I3D 2018): the renderer keeps its analytic
// light, traces rays toward points of the lights, and multiplies the light by the ratio of the light that reaches a
// point past what stands in its way to all of it, which a denoiser estimates from the rays.
//
// The work is two steps, which a renderer calls apart so that an application may give its own denoiser:
//
// 1. The trace (prRenderRayShadowsTrace) casts one ray from each pixel in a frame toward a point of one of the pixel's
//    lights of an area, chosen in proportion to the irradiance that the light gives the pixel's plane, and sampled as
//    the path tracer samples it (pr/render_light_sample.slang). It writes the two sums of the estimator.
// 2. The denoiser (prRenderRayShadowsDenoise) accumulates the sums over the view's frames, and filters them in space,
//    guided by their variance, after Schied et al.'s SVGF (HPG 2017) and AMD's FidelityFX shadow denoiser. It returns
//    each pixel's ratio, which the renderer gives a shading model as the visibility of the pixel's lights of an area
//    (RenderShadingLight::visibility, pr/render_lights.slang). A pixel has one ratio for all its lights of an area.
//
// The denoiser is a first one. Its known failures:
// - A shadow that moves over a surface that does not move lags: the history has no motion to follow, and only its
//   clamp to the samples about each pixel limits the lag.
// - A pixel that its history does not continue, as one that a moving object uncovers, shows the spatial filter of one
//   frame's samples, which is blotchy for a few frames.
// - Detail of a shadow smaller than the filter's footprint, about 30 pixels across in a penumbra, is blurred.
// - Several lights at a pixel share one ratio, weighed by their irradiance, so the shadow of a dim light is lost where
//   a bright one lights the pixel too.
//
// Both steps need bindless. The trace needs a ray scene (pr/render_rays.h), and traces it as its frame state says: by
// the device's ray queries or through the scene in buffers.
//
// Every call is made on the thread that builds frames.

#pragma once

#include "pr/base.h"
#include "pr/gpu_graph.h"
#include "pr/render.h"
#include "pr/render_clusters.h"
#include "pr/render_rays.h"
#include "pr/render_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// What a view's trace reads.
typedef struct PrRenderRayShadowsTraceDesc {
    const PrRenderRayFrame* rays;
    const PrRenderViewFrame* view;
    const PrRenderClusters* clusters;   // the view's lights (prRenderClustersAdd)
    PrGpuGraphTexture depth;            // the view's reversed depth, sampled
    uint32_t seed;                      // the seed of every pixel's sequence of samples
} PrRenderRayShadowsTraceDesc;

// Adds the trace of a view's shadows of its lights of an area, and returns its samples: a texture at the view's extent
// of Rg16F, in which each pixel holds the shadowed sum of the estimator and the unshadowed sum, both scaled so that the
// unshadowed sum has a mean of 1. A pixel without light of an area holds 1 and 1. The points of the view and their
// normals are found from the depth. A ray meets the instances that cast shadows (kPrRenderVisibilityShadow) other than
// blended draws, and the triangles of masked materials whole. Returns none on a device without bindless.
PrGpuGraphTexture prRenderRayShadowsTrace(PrRender* render, PrGpuGraph* graph, const PrRenderRayShadowsTraceDesc* desc);

// What a view's denoiser reads, and how it filters.
typedef struct PrRenderRayShadowsDenoiseDesc {
    const PrRenderViewFrame* view;      // the view, whose histories the denoiser keeps
    PrGpuGraphTexture depth;            // the view's reversed depth, sampled
    PrGpuGraphTexture motion;           // the view's motion (pr/render_reproject.slang), in Rg16F
    PrGpuGraphTexture samples;          // the sums that the trace wrote (prRenderRayShadowsTrace)

    // A texture of unsigned integers whose first channel names each pixel's surface, such as the visibility buffer's,
    // or none. A history whose surface has another number does not continue a pixel.
    PrGpuGraphTexture ids;

    uint32_t iterations;                // of the spatial filter, whose taps spread twice as far at each
    float maxFrames;                    // the most frames that a pixel's history weighs
    float clamp;                        // the deviations about the mean of the neighbors that a history keeps to
    float variance;                     // the deviations of a pixel's ratio over which a tap's weight falls by e
} PrRenderRayShadowsDenoiseDesc;

// Returns a description that filters three times, over at most 32 frames, keeps a history within one deviation of the
// mean of its neighbors, and weighs taps by four deviations. The caller sets the view and the textures.
PrRenderRayShadowsDenoiseDesc prRenderRayShadowsDenoiseDescDefault(void);

// What a view's denoiser makes.
typedef struct PrRenderRayShadowsDenoised {
    // Each pixel's ratio of the light that reaches it to all of it, from 0 to 1, in R16F.
    PrGpuGraphTexture ratio;

    // The sums that the frame keeps for the next, in Rgba16F: the two sums of the estimator, the mean square of the
    // ratio, and the frames that the history holds, 1 where it begins.
    PrGpuGraphTexture history;
} PrRenderRayShadowsDenoised;

// Adds the denoiser of a view's traced shadows, and returns what it makes. Returns none on a device without bindless.
PrRenderRayShadowsDenoised prRenderRayShadowsDenoise(PrRender* render, PrGpuGraph* graph,
    const PrRenderRayShadowsDenoiseDesc* desc);

// A denoiser that a renderer calls in place of prRenderRayShadowsDenoise, with `context`.
typedef PrRenderRayShadowsDenoised (*PrRenderRayShadowsDenoiseFn)(void* PR_NULLABLE context, PrRender* render,
    PrGpuGraph* graph, const PrRenderRayShadowsDenoiseDesc* desc);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
