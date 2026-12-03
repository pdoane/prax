// The deferred frame renderer, which draws on a device with bindless.
//
// It draws the surfaces of the material types that its G-buffer stores into the G-buffer's targets, then lights each
// pixel once from what the targets hold, in one shader that dispatches on the pixel's shading model, and then draws
// every other surface over the lit color as a forward renderer does: the material types that the G-buffer does not
// store, the blended materials, and the materials that read the scene behind them. A view has one sample per pixel.
// Each view bins the light set into clusters (prRenderClustersAdd), a pixel is shaded by the lights of the cluster that
// its depth finds, and one directional light casts shadows through one shadow map.
//
// The G-buffer's layout is an input of the renderer's shaders, not of the renderer: pr_render_gbuffer_shaders
// (render_gbuffer_shaders.cmake) compiles the renderer's passes with a shader set and a layout, which names its
// targets, their formats, how each shading model that it stores packs its surface into them and unpacks it back
// (pr/render_gbuffer.slang), and which of the set's material types it stores. The renderer reads the layout's targets
// and formats from the shaders that it is created with.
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
//   3. calls prRenderGbufferAdd with the contents and every view;
//   4. adds passes of its own that read the textures that the views return, which include the G-buffer's targets;
//   5. records the graph.
//
// One thread at a time uses a deferred renderer: the thread that builds frames.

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
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Renderers

// The pipelines and the shader libraries that the deferred renderer draws a renderer's scenes with.
typedef struct PrRenderGbuffer PrRenderGbuffer;

// The most targets of a G-buffer.
enum { kPrRenderGbufferMaxTargets = kPrGpuMaxColorAttachments };

// The deferred renderer's passes that call a shader set's materials, compiled with one set and one layout of the
// G-buffer by pr_render_gbuffer_shaders (render_gbuffer_shaders.cmake), the names of their entry points, and the
// layout's targets. The structure is constant data of the program.
typedef struct PrRenderGbufferShaders {
    const PrRenderShaderSet* set;

    // The libraries of the shadow's masked depth, of the G-buffer's surfaces, of the lighting, and of the surfaces that
    // are drawn over the lit color, for a device with bindless.
    PrByteView depthMaskHandles;
    PrByteView geometryHandles;
    PrByteView lightHandles;
    PrByteView surfaceHandles;

    // By geometry of the set (PrRenderGeometry), the vertex shaders of the depth, of the G-buffer's surfaces and of the
    // other surfaces, and the masked depth's fragment shader. By shader of the set (prRenderShaderSetShader), the
    // fragment shader that writes the G-buffer, and by class of shading (PrRenderShadingClass) and then by shader, the
    // fragment shader of the other surfaces. A shader's G-buffer shader is empty if the layout does not store its
    // material type: the renderer draws its surfaces forward.
    const PrStringView* depthMaskVertex;
    const PrStringView* depthMaskFragment;
    const PrStringView* geometryVertex;
    const PrStringView* geometryFragment;
    const PrStringView* surfaceVertex;
    const PrStringView* PR_NONNULL surfaceFragment[PrRenderShadingClass_Count];

    // The layout's targets, by the index of the field of its structure that each holds.
    uint32_t targetCount;
    const PrGpuFormat* targetFormats;
} PrRenderGbufferShaders;

// Creates a deferred renderer for `render`, which outlives it, with `shaders`, which are compiled with the renderer's
// shader set (prRenderShaderSet), or with the ones compiled with the library's own set and the renderer's default
// layout if it is null. Returns NotSupported on a device without PrGpuFeatureFlag_Bindless, or if the device takes none
// of its shaders, and the status of the device's failure otherwise. On failure, `*out` is null.
PrStatus prRenderGbufferCreate(PrRender* render, const PrRenderGbufferShaders* PR_NULLABLE shaders,
    PrRenderGbuffer* PR_NULLABLE* PR_NONNULL out);

// Frees the deferred renderer. The device's work that uses its pipelines may still be running.
void prRenderGbufferDestroy(PrRenderGbuffer* PR_NULLABLE gbuffer);

// The pipelines that a deferred renderer has made for its draws, and the seconds that making them took. It makes a
// pipeline when a pass first draws with it, so the numbers grow as content of new kinds arrives.
typedef struct PrRenderGbufferPipelineInfo {
    uint32_t count;
    double seconds;
} PrRenderGbufferPipelineInfo;

// Returns the pipelines that the deferred renderer has made.
PrRenderGbufferPipelineInfo prRenderGbufferPipelineInfo(const PrRenderGbuffer* gbuffer);

// ---------------------------------------------------------------------------------------------------------------------
// Frames

// What a view's color shows: the lit scene, what the G-buffer holds where it stores a surface, for a look at the
// G-buffer, or what the view's traced shadows are made from.
enum {
    PrRenderGbufferShow_Lit,
    PrRenderGbufferShow_Target,         // the four channels of the target `showTarget`, as they are stored
    PrRenderGbufferShow_Normal,         // the normal that the layout restores, mapped from -1 to 1 into 0 to 1
    PrRenderGbufferShow_ShadowSamples,  // the ratio of each pixel's one sample of the trace, black to white
    PrRenderGbufferShow_ShadowRatio,    // the denoised ratio, black to white
    PrRenderGbufferShow_Motion,         // x in red and y in green, about a middle gray, 1/32 for each pixel
    PrRenderGbufferShow_Disocclusion,   // red where the denoiser's history does not continue the pixel
    PrRenderGbufferShow_History,        // the frames of the denoiser's history, black to white at 32
    PrRenderGbufferShow_Count,
};
typedef uint8_t PrRenderGbufferShow;

// A view of the frame's contents.
typedef struct PrRenderGbufferViewDesc {
    PrCamera camera;
    PrUVec2 extent;             // of the view's color, depth and targets, in pixels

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

    PrRenderGbufferShow show;
    uint8_t showTarget;         // the target that PrRenderGbufferShow_Target shows

    // The view's frame (prRenderViewFrame), which keeps what outlives the frame for the view, or null. Its camera with
    // jitter (prRenderViewFrameCamera) is `camera`, and its extent `extent`.
    const PrRenderViewFrame* PR_NULLABLE frame;

    // The lights of an area are shadowed by rays of the frame's ray scene (pr/render_ray_shadows.h), in a view that has
    // a frame, of a frame that has a ray scene. Otherwise they cast no shadow. The motion that the denoiser follows is
    // the camera's alone (prRenderViewFrameMotion): the G-buffer stores no motion, and the lighting does not know which
    // surface a pixel shows, so a pixel of an object that moves starts its history again.
    bool areaShadows;
} PrRenderGbufferViewDesc;

// Returns a view that sees every instance, lit, with an exposure of 1, the shadow map's shadows and no traced shadows.
// The caller sets the camera and the extent.
PrRenderGbufferViewDesc prRenderGbufferViewDescDefault(void);

// The textures of the frame that a view's passes write.
typedef struct PrRenderGbufferViewTextures {
    // The view's color: scene-referred linear sRGB times the view's exposure, in Rgba16F.
    PrGpuGraphTexture color;

    // The view's depth in D32F, reversed, or none unless the view keeps its depth.
    PrGpuGraphTexture depth;

    // The G-buffer's targets, by the index of the layout's field, in the layout's formats. A pixel holds a surface of a
    // stored type where the G-buffer's surfaces are the nearest, and what the target was cleared to elsewhere.
    PrGpuGraphTexture targets[kPrRenderGbufferMaxTargets];
    uint32_t targetCount;
} PrRenderGbufferViewTextures;

// The contents of one frame, what lights them, and its views.
typedef struct PrRenderGbufferDesc {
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
    // sets, and a denoiser of the application's that the renderer calls in its place, with `denoiserContext`, or null.
    PrRenderRayShadowsDenoiseDesc denoise;
    PrRenderRayShadowsDenoiseFn PR_NULLABLE denoiser;
    void* PR_NULLABLE denoiserContext;

    const PrRenderGbufferViewDesc* PR_NULLABLE views;
    uint32_t viewCount;
} PrRenderGbufferDesc;

// Returns a frame of no contents, no lights, a black environment, no probe volume, a shadow map of 2048 texels, no ray
// scene, the denoiser's default options, and no views.
PrRenderGbufferDesc prRenderGbufferDescDefault(void);

// Adds the passes that draw the frame's views to `graph`, and writes the textures that each view's passes write to
// `out`, `viewCount` of them. The passes that the views share, such as the shadow map's, are added once, and the graph
// records them only if a view that it records reads them. A view of an empty extent has no textures.
void prRenderGbufferAdd(PrRenderGbuffer* gbuffer, PrGpuGraph* graph, const PrRenderGbufferDesc* desc,
    PrRenderGbufferViewTextures* PR_NULLABLE out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
