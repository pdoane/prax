// The ray tracing debug renderer: a frame renderer that draws a frame's views by tracing rays through a ray scene
// (pr/render_rays.h), so that what rays meet can be seen beside what the other renderers draw.
//
// A view draws in one of two modes. Shade traces a ray through each pixel's center and shades what it meets with the
// scene's materials and the light set, by the functions that every renderer calls, with the shadow of one directional
// light traced by a second ray. It needs a device with bindless, whose shaders reach a hit's vertices. Occlusion traces
// each pixel's ray and then rays about the normal of what it meets, and shows how much of the hemisphere within a
// radius is open, accumulated over frames in a texture of the application's. It draws on both binding tiers.
//
// The renderer traces the device's acceleration structures where the ray scene keeps them, and the scene in buffers
// otherwise. It includes only lib/render's public headers.
//
// One thread at a time uses a renderer: the thread that builds frames.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/camera.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/render.h"
#include "pr/render_frame.h"
#include "pr/render_probes.h"
#include "pr/render_rays.h"
#include "pr/render_scene.h"
#include "pr/render_shaders.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Renderers

// The pipelines and the shader libraries that the debug renderer draws with.
typedef struct PrRenderTrace PrRenderTrace;

// The renderer's passes that call a shader set's materials, compiled with one set by pr_render_trace_shaders
// (render_trace_shaders.cmake): the shading, for a device with bindless that traces the scene in buffers, and for one
// with ray queries. The structure is constant data of the program.
typedef struct PrRenderTraceShaders {
    const PrRenderShaderSet* set;
    PrByteView shadeHandles;
    PrByteView shadeRays;
} PrRenderTraceShaders;

// Creates a debug renderer for `render`, which outlives it, with `shaders`, which are compiled with the renderer's
// shader set, or with the ones compiled with the library's own set if it is null. Returns NotSupported if the device
// takes none of its shaders, and the status of the device's failure otherwise. On failure, `*out` is null.
PrStatus prRenderTraceCreate(PrRender* render, const PrRenderTraceShaders* PR_NULLABLE shaders,
    PrRenderTrace* PR_NULLABLE* PR_NONNULL out);

// Frees the renderer. The device's work that uses its pipelines may still be running.
void prRenderTraceDestroy(PrRenderTrace* PR_NULLABLE trace);

// ---------------------------------------------------------------------------------------------------------------------
// Frames

// What a view shows.
enum {
    PrRenderTraceMode_Shade,
    PrRenderTraceMode_Occlusion,
};
typedef uint8_t PrRenderTraceMode;

// A view of the frame's ray scene.
typedef struct PrRenderTraceViewDesc {
    PrCamera camera;
    PrUVec2 extent;             // of the view's color, in pixels
    PrRenderTraceMode mode;
    uint32_t mask;              // the visibility bits of the instances that the view's rays see
    float exposure;             // the factor that scales the scene's luminance into the view's color

    // In Shade, the light of the set whose shadow a ray traces, or kPrRenderNoLight for none. Every other light is
    // unshadowed.
    uint32_t shadowLight;

    // In Occlusion: the distance within which a ray is occluded, the rays that each pixel traces in the frame, and the
    // texture of R32F that holds the mean of the open part over the frames, the application's, with storage usage and
    // the view's extent. `sample` counts the frames that the texture holds: zero begins it again.
    float radius;
    uint32_t samples;
    PrGpuGraphTexture accumulation;
    uint32_t sample;
} PrRenderTraceViewDesc;

// Returns a view in Shade that sees every instance, with an exposure of 1 and no shadow, and in Occlusion a radius of
// 1, 4 rays a pixel and no texture. The caller sets the camera and the extent.
PrRenderTraceViewDesc prRenderTraceViewDescDefault(void);

// The frame's ray scene, what lights it, and its views.
typedef struct PrRenderTraceDesc {
    const PrRenderRayFrame* rays;

    // The light set, the environment that lights the surfaces and is the background, or a black one if its cube is
    // none, and the frame's time in seconds.
    PrRenderScene lights;
    PrRenderFrameEnvironment environment;
    float time;

    // In Shade, the probe volume that gives the surfaces their diffuse light and hides the environment from them
    // (prRenderProbeVolumeFrame), or null for the environment alone.
    const PrRenderProbeFrame* PR_NULLABLE probes;

    const PrRenderTraceViewDesc* PR_NULLABLE views;
    uint32_t viewCount;
} PrRenderTraceDesc;

// Returns a frame of no ray scene, no lights, a black environment, no probe volume and no views.
PrRenderTraceDesc prRenderTraceDescDefault(void);

// Adds the passes that draw the frame's views to `graph`, and writes each view's color to `colors`, `viewCount` of
// them: scene-referred linear sRGB times the view's exposure in Shade, and the open part of the hemisphere in
// Occlusion, in Rgba16F. A view of an empty extent, or one in Shade on a device without bindless, has none.
void prRenderTraceAdd(PrRenderTrace* trace, PrGpuGraph* graph, const PrRenderTraceDesc* desc,
    PrGpuGraphTexture* PR_NULLABLE colors);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
