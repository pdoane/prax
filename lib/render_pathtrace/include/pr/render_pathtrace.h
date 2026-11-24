// The path tracer: a frame renderer that draws a frame's views by tracing paths through a ray scene (pr/render_rays.h),
// as a reference that the other renderers' approximations are measured against.
//
// The tracer shades every surface with the scene's materials, through the scattering of their shading models
// (IRenderSurface, pr/render_surface.slang), which a model shares with the rasterizers' lighting. It lights them with
// the light set's lights, the environment and what the surfaces emit. Each frame adds samples to a view's accumulation,
// a history of the application's view (PrRenderView, pr/render_view.h), so a view that holds still converges. The
// accumulation begins again when the camera, the extent, the light set, the environment, the time or the frame's
// options change, when a frame of the renderer applies a change (prRenderRevision), or when the view is reset.
//
// The tracer runs on a device with bindless: its shaders reach a hit's vertices and material by handle. It traces the
// device's acceleration structures where the ray scene keeps them, and the scene in buffers otherwise. It includes only
// lib/render's public headers.
//
// One thread at a time uses a tracer: the thread that builds frames.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/render.h"
#include "pr/render_frame.h"
#include "pr/render_rays.h"
#include "pr/render_scene.h"
#include "pr/render_shaders.h"
#include "pr/render_view.h"
#include "pr/status.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Tracers

// The pipelines and the shader libraries that the path tracer draws with.
typedef struct PrRenderPathtrace PrRenderPathtrace;

// The tracer's pass compiled with one shader set by pr_render_pathtrace_shaders (render_pathtrace_shaders.cmake): for a
// device with bindless that traces the scene in buffers, and for one with ray queries. The structure is constant data
// of the program.
typedef struct PrRenderPathtraceShaders {
    const PrRenderShaderSet* set;
    PrByteView traceHandles;
    PrByteView traceRays;
} PrRenderPathtraceShaders;

// Creates a path tracer for `render`, which outlives it, with `shaders`, which are compiled with the renderer's shader
// set, or with the ones compiled with the library's own set if it is null. Returns NotSupported on a device without
// bindless, and the status of the device's failure otherwise. On failure, `*out` is null.
PrStatus prRenderPathtraceCreate(PrRender* render, const PrRenderPathtraceShaders* PR_NULLABLE shaders,
    PrRenderPathtrace* PR_NULLABLE* PR_NONNULL out);

// Frees the tracer. The device's work that uses its pipelines may still be running.
void prRenderPathtraceDestroy(PrRenderPathtrace* PR_NULLABLE pathtrace);

// ---------------------------------------------------------------------------------------------------------------------
// Frames

// A view of the frame's ray scene.
typedef struct PrRenderPathtraceViewDesc {
    // The view's frame, whose camera and extent the view draws, and whose view keeps the sum of the samples
    // (prRenderViewFrame).
    const PrRenderViewFrame* PR_NULLABLE frame;

    uint32_t mask;                  // the visibility bits of the instances that the view's rays see
    float exposure;                 // the factor that scales the scene's luminance into the view's color

    // The thin lens of a depth of field: the radius of the lens's aperture in the world's units, or 0 for a pinhole,
    // and the distance along the camera's axis at which the view is sharp.
    float lensRadius;
    float focusDistance;

    // The samples of each pixel that the frame adds, and the most that the view holds, past which a frame adds none, or
    // 0 for no limit.
    uint32_t samples;
    uint32_t sampleLimit;
} PrRenderPathtraceViewDesc;

// Returns a view that sees every instance, with an exposure of 1, a pinhole, one sample a frame and no limit. The
// caller sets the frame.
PrRenderPathtraceViewDesc prRenderPathtraceViewDescDefault(void);

// How a frame's paths gather the light of a source that next-event estimation samples and a scattered ray also meets: a
// light of an area, the environment, and the triangles that emit. Next-event estimation samples the emitting triangles
// by their power, which the tracer finds again on the device in a frame after the renderer's revision changes
// (prRenderRevision). A punctual or directional light is sampled alone by each estimator, since no ray meets it. Each
// estimator converges to the same image. The two that use one strategy alone serve to measure the combined one against.
enum {
    // Each light sample and each ray that meets a source is weighted against the other strategy by the power heuristic,
    // so that the weights of the two for one path sum to 1.
    PrRenderPathtraceEstimator_Combined,

    // The light samples alone gather a source's light. A scattered ray that meets it gathers nothing, unless no light
    // sample could have reached it. It converges slowly where a glossy surface reflects a large source.
    PrRenderPathtraceEstimator_Samples,

    // The scattered rays alone gather a source's light, and next-event estimation samples only the punctual and
    // directional lights. It converges slowly for small and bright sources.
    PrRenderPathtraceEstimator_Rays,
};
typedef uint8_t PrRenderPathtraceEstimator;

// The frame's ray scene, what lights it, how its paths are traced, and its views.
typedef struct PrRenderPathtraceDesc {
    const PrRenderRayFrame* PR_NULLABLE rays;

    // The light set, the environment that lights the surfaces and is the background, or a black one if its cube is
    // none, and the frame's time in seconds.
    PrRenderScene lights;
    PrRenderFrameEnvironment environment;
    float time;

    // The most surfaces that a path scatters off, and the bounces after which Russian roulette may end a path.
    uint32_t maxBounces;
    uint32_t rouletteBounces;

    // The largest luminance that a sample adds past the camera's ray, which hides rare bright paths at the cost of a
    // bias, or 0 for none.
    float clamp;

    uint32_t seed;                  // the seed of every pixel's sequence of numbers
    PrRenderPathtraceEstimator estimator;

    const PrRenderPathtraceViewDesc* PR_NULLABLE views;
    uint32_t viewCount;
} PrRenderPathtraceDesc;

// Returns a frame of no ray scene, no lights, a black environment and no views, whose paths scatter off at most 16
// surfaces, with Russian roulette after 3, no clamp, and the combined estimator.
PrRenderPathtraceDesc prRenderPathtraceDescDefault(void);

// What the passes of a view of the frame make.
typedef struct PrRenderPathtraceViewResult {
    // The mean of the samples that the view holds, as scene-referred linear sRGB times the view's exposure, in Rgba16F.
    PrGpuGraphTexture color;

    uint32_t samples;               // the samples of each pixel that the view holds after the frame
} PrRenderPathtraceViewResult;

// Adds the passes that trace the frame's views to `graph`, and writes what each view's passes make to `out`,
// `viewCount` of them. A view of an empty extent, or one without a frame, has no color.
void prRenderPathtraceAdd(PrRenderPathtrace* pathtrace, PrGpuGraph* graph, const PrRenderPathtraceDesc* desc,
    PrRenderPathtraceViewResult* PR_NULLABLE out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
