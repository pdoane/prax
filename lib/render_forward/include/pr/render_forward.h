// The forward frame renderer. It draws on every device.
//
// It first draws depth alone. It then shades each surface in the surface's own draw, into multisampled targets that
// resolve into the view's color. Each material type has a pipeline of its own. One directional light casts shadows
// through one shadow map. Each view bins the light set into clusters (prRenderClustersAdd), and a surface is shaded by
// the lights of its point's cluster, with bindless and through slots alike.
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
//   3. calls prRenderForwardAdd with the contents and every view;
//   4. adds passes of its own that read the textures that the views return;
//   5. records the graph.
//
// One thread at a time uses a forward renderer: the thread that builds frames.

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

// The pipelines and the shader libraries that the forward renderer draws a renderer's scenes with.
typedef struct PrRenderForward PrRenderForward;

// The forward renderer's passes that call a shader set's materials, compiled with one set by pr_render_forward_shaders
// (render_forward_shaders.cmake), and the names of their entry points. The structure is constant data of the program.
typedef struct PrRenderForwardShaders {
    const PrRenderShaderSet* set;

    // The libraries of the masked depth and of the surfaces, for a device with bindless and for the slots alone.
    PrByteView depthMaskHandles;
    PrByteView depthMaskSlots;
    PrByteView surfaceHandles;
    PrByteView surfaceSlots;

    // By geometry of the set (PrRenderGeometry), the vertex shaders of the depth and of the surfaces, and the masked
    // depth's fragment shader. By class of shading (PrRenderShadingClass) and then by shader of the set
    // (prRenderShaderSetShader), the surfaces' fragment shader.
    const PrStringView* depthMaskVertex;
    const PrStringView* depthMaskFragment;
    const PrStringView* surfaceVertex;
    const PrStringView* PR_NONNULL surfaceFragment[PrRenderShadingClass_Count];
} PrRenderForwardShaders;

// Creates a forward renderer for `render`, which outlives it, with `shaders`, which are compiled with the renderer's
// shader set (prRenderShaderSet), or with the ones compiled with the library's own set if it is null. Returns
// NotSupported if the device takes none of its shaders, and the status of the device's failure otherwise. On failure,
// `*out` is null.
PrStatus prRenderForwardCreate(PrRender* render, const PrRenderForwardShaders* PR_NULLABLE shaders,
    PrRenderForward* PR_NULLABLE* PR_NONNULL out);

// Frees the forward renderer. The device's work that uses its pipelines may still be running.
void prRenderForwardDestroy(PrRenderForward* PR_NULLABLE forward);

// The pipelines that a forward renderer has made for its draws, and the seconds that making them took. It makes a
// pipeline when a pass first draws with it, so the numbers grow as content of new kinds arrives.
typedef struct PrRenderForwardPipelineInfo {
    uint32_t count;
    double seconds;
} PrRenderForwardPipelineInfo;

// Returns the pipelines that the forward renderer has made.
PrRenderForwardPipelineInfo prRenderForwardPipelineInfo(const PrRenderForward* forward);

// ---------------------------------------------------------------------------------------------------------------------
// Frames

// What a view shows of the frame's probe volume, for debugging: nothing, or a sphere at each probe, at its place after
// relocation, that shows one of the following. The spheres need a device with bindless.
enum {
    PrRenderForwardProbeView_None,
    PrRenderForwardProbeView_Irradiance,    // the probe's irradiance toward each of the sphere's normals
    PrRenderForwardProbeView_Kinds,         // new probes blue, awake ones green, asleep ones yellow, those off red

    // The probe's offset from its place on the grid, as a part of the most that relocation moves a probe, half a
    // spacing along an axis: black for none, and white for the most.
    PrRenderForwardProbeView_Offsets,

    // The residual of the probe's last update (PrRenderProbeState::residual): red where the update asked for more
    // light, blue where it asked for less, full at a residual of 0.25, and gray for a probe that is not awake.
    PrRenderForwardProbeView_Residuals,
};
typedef uint8_t PrRenderForwardProbeView;

// A view of the frame's contents.
typedef struct PrRenderForwardViewDesc {
    PrCamera camera;
    PrUVec2 extent;             // of the view's color and depth, in pixels

    // The samples per pixel: 1, 2, 4 or 8. A device that lacks the number draws with the most that it has below it
    // (PrGpuDeviceInfo::sampleCounts).
    uint8_t samples;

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
    PrRenderForwardProbeView probeView;
} PrRenderForwardViewDesc;

// Returns a view with 4 samples that sees every instance, with an exposure of 1 and shadows. The caller sets the camera
// and the extent.
PrRenderForwardViewDesc prRenderForwardViewDescDefault(void);

// The textures of the frame that a view's passes write.
typedef struct PrRenderForwardViewTextures {
    // The view's color: scene-referred linear sRGB times the view's exposure, in Rgba16F, at one sample per pixel.
    PrGpuGraphTexture color;

    // The view's depth in D32F, reversed, at the view's samples, or none unless the view keeps its depth.
    PrGpuGraphTexture depth;
} PrRenderForwardViewTextures;

// The contents of one frame, what lights them, and its views.
typedef struct PrRenderForwardDesc {
    // The contents that the views draw, in the order that their draws are composed: a content's blended draws are drawn
    // over those of the contents before it (pr/render_content.h).
    PrRenderContentFrame* PR_NONNULL const* PR_NULLABLE contents;
    uint32_t contentCount;

    // The light set: the scene whose lights light the contents (prRenderSceneFrameLights), which may be a scene of the
    // contents or one of lights alone. Its first directional light that casts shadows casts them, through a shadow map
    // of `shadowMapSize` texels a side, or none for zero.
    PrRenderScene lights;
    uint32_t shadowMapSize;

    // How each view's lights are binned into clusters, on a device with bindless (prRenderClustersAdd).
    PrRenderClusterOptions clusters;

    // The environment that lights the surfaces and is the background, or a black one if its cube is none, and the
    // frame's time in seconds, which materials that change with time read.
    PrRenderFrameEnvironment environment;
    float time;

    // The probe volume that gives the surfaces their diffuse light and hides the environment from them
    // (prRenderProbeVolumeFrame), or null for the environment alone. A device without bindless reads no volume.
    const PrRenderProbeFrame* PR_NULLABLE probes;

    const PrRenderForwardViewDesc* PR_NULLABLE views;
    uint32_t viewCount;
} PrRenderForwardDesc;

// Returns a frame of no contents, no lights, a black environment, no probe volume, a shadow map of 2048 texels, and no
// views.
PrRenderForwardDesc prRenderForwardDescDefault(void);

// Adds the passes that draw the frame's views to `graph`, and writes the textures that each view's passes write to
// `out`, `viewCount` of them. The passes that the views share, such as the shadow map's, are added once, and the graph
// records them only if a view that it records reads them. A view of an empty extent has no textures.
void prRenderForwardAdd(PrRenderForward* forward, PrGpuGraph* graph, const PrRenderForwardDesc* desc,
    PrRenderForwardViewTextures* PR_NULLABLE out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
