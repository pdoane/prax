// The visibility buffer frame renderer, which draws on a device with bindless.
//
// It draws which triangle each pixel shows, and then shades each pixel once. The shading draws once for each shader of
// the set that the view shows, a material type on a kind of geometry, with a fragment shader that holds that type and
// its shading model alone. Blended materials are drawn over the result, each surface shaded as it is drawn. A view has
// one sample per pixel. Each view bins the light set into clusters (prRenderClustersAdd), a pixel is shaded by the
// lights of the cluster that its depth finds, and one directional light casts shadows through one shadow map. A view
// may trace the shadows of its lights of an area (pr/render_ray_shadows.h).
//
// The renderer draws the contents that its description names, and knows no kind of content (pr/render_content.h).
// lib/render's mesh content draws a scene's instances. An application may write other kinds. The light set, the
// environment and the time are parameters of the frame too: the light set is a scene, whose lights the renderer reads
// from the scene's buffer (prRenderSceneFrameLights), and the application reads the environment and the time from a
// scene (prRenderSceneFrameEnvironment, prRenderSceneTime) or passes its own.
//
// The renderer includes only lib/render's public headers. An application that wants another frame copies this library
// and changes it.
//
// The application owns its frame. Each frame, it:
//   1. begins lib/render's frame (prRenderFrameBegin) and its graph;
//   2. prepares each of its contents once for the graph (prRenderContentPrepare);
//   3. calls prRenderVisbufferAdd with the contents and every view;
//   4. adds passes of its own that read the textures that the views return;
//   5. records the graph.
//
// One thread at a time uses a visibility buffer renderer: the thread that builds frames.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/camera.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/render.h"
#include "pr/render_clusters.h"
#include "pr/render_content.h"
#include "pr/render_frame.h"
#include "pr/render_probes.h"
#include "pr/render_ray_shadows.h"
#include "pr/render_rays.h"
#include "pr/render_scene.h"
#include "pr/render_shaders.h"
#include "pr/render_view.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Renderers

// The pipelines and the shader libraries that the visibility buffer renderer draws a renderer's scenes with.
typedef struct PrRenderVisbuffer PrRenderVisbuffer;

// The visibility buffer renderer's passes that call a shader set's materials, compiled with one set by
// pr_render_visbuffer_shaders (render_visbuffer_shaders.cmake), and the names of their entry points. The structure is
// constant data of the program.
typedef struct PrRenderVisbufferShaders {
    const PrRenderShaderSet* set;

    // The libraries of the shadow's masked depth, of the blended surfaces, and of the visibility and its shading, for a
    // device with bindless.
    PrByteView depthMaskHandles;
    PrByteView surfaceHandles;
    PrByteView visibilityHandles;

    // By geometry of the set (PrRenderGeometry), the vertex shaders of the depth and of the surfaces, and the masked
    // depth's fragment shader. By class of shading (PrRenderShadingClass) and then by shader of the set
    // (prRenderShaderSetShader), the surfaces' fragment shader. By kind of geometry (PrRenderGeometryKind), the
    // visibility's vertex shader and its fragment shaders, of every material and of a masked one, which are empty for a
    // kind without triangles: the renderer draws such a kind's blended draws alone.
    const PrStringView* depthMaskVertex;
    const PrStringView* depthMaskFragment;
    const PrStringView* surfaceVertex;
    const PrStringView* PR_NONNULL surfaceFragment[PrRenderShadingClass_Count];
    const PrStringView* visibilityVertex;
    const PrStringView* visibilityFragment;
    const PrStringView* visibilityMaskFragment;

    // By class of shading and then by shader of the set, the fragment shader that shades the pixels of the shader's
    // triangles, which is empty for a kind without triangles.
    const PrStringView* PR_NONNULL shadeFragment[PrRenderShadingClass_Count];
} PrRenderVisbufferShaders;

// Creates a visibility buffer renderer for `render`, which outlives it, with `shaders`, which are compiled with the
// renderer's shader set (prRenderShaderSet), or with the ones compiled with the library's own set if it is null.
// Returns NotSupported on a device without PrGpuFeatureFlag_Bindless, or if the device takes none of its shaders, and
// the status of the device's failure otherwise. On failure, `*out` is null.
PrStatus prRenderVisbufferCreate(PrRender* render, const PrRenderVisbufferShaders* PR_NULLABLE shaders,
    PrRenderVisbuffer* PR_NULLABLE* PR_NONNULL out);

// Frees the visibility buffer renderer. The device's work that uses its pipelines may still be running.
void prRenderVisbufferDestroy(PrRenderVisbuffer* PR_NULLABLE visbuffer);

// The pipelines that a visibility buffer renderer has made for its draws, and the seconds that making them took. It
// makes a pipeline when a pass first draws with it, so the numbers grow as content of new kinds arrives.
typedef struct PrRenderVisbufferPipelineInfo {
    uint32_t count;
    double seconds;
} PrRenderVisbufferPipelineInfo;

// Returns the pipelines that the visibility buffer renderer has made.
PrRenderVisbufferPipelineInfo prRenderVisbufferPipelineInfo(const PrRenderVisbuffer* visbuffer);

// ---------------------------------------------------------------------------------------------------------------------
// Frames

// What a view shows in place of its color, to see what its traced shadows are made from.
enum {
    PrRenderVisbufferShow_Color,
    PrRenderVisbufferShow_ShadowSamples,    // the ratio of each pixel's one sample of the trace, black to white
    PrRenderVisbufferShow_ShadowRatio,      // the denoised ratio, black to white
    PrRenderVisbufferShow_Motion,           // x in red and y in green, about a middle gray, 1/32 for each pixel
    PrRenderVisbufferShow_Disocclusion,     // red where the denoiser's history does not continue the pixel
    PrRenderVisbufferShow_History,          // the frames of the denoiser's history, black to white at 32
    PrRenderVisbufferShow_Count,
};
typedef uint8_t PrRenderVisbufferShow;

// A view of the frame's contents.
typedef struct PrRenderVisbufferViewDesc {
    PrCamera camera;
    PrUVec2 extent;             // of the view's color and depth, in pixels

    // The view sees the instances whose visibility mask shares a bit with this one. kPrRenderVisibilityShadow is not a
    // bit of a view: an instance with that bit alone casts shadows and is seen by no view.
    uint32_t mask;

    // The factor that scales the scene's luminance, in nits, into the values of the view's color, which are half
    // floats: a photometric scene, whose daylight reaches tens of thousands of nits and whose sun's highlights reach
    // far more than a half float holds, is exposed before it is stored (prRenderExposureFromEv100). 1 keeps the scene's
    // values. Every surface and the background are scaled alike, and a surface that reads the scene behind it reads the
    // scene's own values.
    float exposure;

    bool shadows;               // surfaces are shadowed by the scene's shadow map
    bool keepsDepth;            // the view's depth is kept for the application's later passes

    // The view's frame (prRenderViewFrame), which keeps what outlives the frame for the view, or null. Its camera with
    // jitter (prRenderViewFrameCamera) is `camera`, and its extent `extent`.
    const PrRenderViewFrame* PR_NULLABLE frame;

    // The lights of an area are shadowed by rays of the frame's ray scene (pr/render_ray_shadows.h), in a view that has
    // a frame, of a frame that has a ray scene. Otherwise they cast no shadow.
    bool areaShadows;

    PrRenderVisbufferShow show;
} PrRenderVisbufferViewDesc;

// Returns a view that sees every instance, with an exposure of 1, the shadow map's shadows, no traced shadows and its
// color. The caller sets the camera and the extent.
PrRenderVisbufferViewDesc prRenderVisbufferViewDescDefault(void);

// The textures of the frame that a view's passes write.
typedef struct PrRenderVisbufferViewTextures {
    // The view's color: scene-referred linear sRGB times the view's exposure, in Rgba16F.
    PrGpuGraphTexture color;

    // The view's depth in D32FS8, reversed, or none unless the view keeps its depth. Its stencil is the renderer's.
    PrGpuGraphTexture depth;
} PrRenderVisbufferViewTextures;

// The contents of one frame, what lights them, and its views.
typedef struct PrRenderVisbufferDesc {
    // The contents that the views draw, in the order that their draws are composed: a content's blended draws are drawn
    // over those of the contents before it (pr/render_content.h).
    PrRenderContentFrame* PR_NONNULL const* PR_NULLABLE contents;
    uint32_t contentCount;

    // The light set: the scene whose lights light the contents (prRenderSceneFrameLights), which may be a scene of the
    // contents or one of lights alone. Its first directional light that casts shadows casts them, through a shadow map
    // of `shadowMapSize` texels a side, or none for zero.
    PrRenderScene lights;
    uint32_t shadowMapSize;

    // How each view's lights are binned into clusters (prRenderClustersAdd).
    PrRenderClusterOptions clusters;

    // The environment that lights the surfaces and is the background, or a black one if its cube is none, and the
    // frame's time in seconds, which materials that change with time read.
    PrRenderFrameEnvironment environment;
    float time;

    // The probe volume that gives the surfaces their diffuse light and hides the environment from them
    // (prRenderProbeVolumeFrame), or null for the environment alone.
    const PrRenderProbeFrame* PR_NULLABLE probes;

    // The ray scene that a view's traced shadows meet (prRenderRaySceneFrame), or null for none.
    const PrRenderRayFrame* PR_NULLABLE rays;

    // How traced shadows are denoised: the options of prRenderRayShadowsDenoise, whose view and textures the renderer
    // sets, and a denoiser of the application's that the renderer calls in its place, with `denoiseContext`, or null.
    PrRenderRayShadowsDenoiseDesc denoise;
    PrRenderRayShadowsDenoiseFn PR_NULLABLE denoiser;
    void* PR_NULLABLE denoiserContext;

    const PrRenderVisbufferViewDesc* PR_NULLABLE views;
    uint32_t viewCount;
} PrRenderVisbufferDesc;

// Returns a frame of no contents, no lights, a black environment, no probe volume, a shadow map of 2048 texels, no ray
// scene, the denoiser's default options, and no views.
PrRenderVisbufferDesc prRenderVisbufferDescDefault(void);

// Adds the passes that draw the frame's views to `graph`, and writes the textures that each view's passes write to
// `out`, `viewCount` of them. The passes that the views share, such as the shadow map's, are added once, and the graph
// records them only if a view that it records reads them. A view of an empty extent has no textures.
void prRenderVisbufferAdd(PrRenderVisbuffer* visbuffer, PrGpuGraph* graph, const PrRenderVisbufferDesc* desc,
    PrRenderVisbufferViewTextures* PR_NULLABLE out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
