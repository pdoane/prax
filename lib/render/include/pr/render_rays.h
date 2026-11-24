// Ray scenes: what a ray meets among a scene's instances of meshes, which shaders ask through pr/render_rays.slang.
//
// A ray scene is a retained object of the application's, created once for a scene as a mesh content is. It keeps a
// bottom level for each mesh that the scene's instances draw, one for each instance that deforms, and a top level over
// the instances. A device with ray queries keeps them as its acceleration structures (pr/gpu_ray.h). Every other
// device, and a renderer created to trace in software (PrRenderOptions::rayTracing), keeps them in one buffer that
// shaders traverse (pr/render_ray_records.h), which serves both binding tiers.
//
// The scene changes only through the scene's updates. A mesh's bottom level is built once, when its data arrives: the
// tree in buffers on the thread that sets the data (prRenderMeshSetData), and a device's structure in the first frame
// that draws it. An instance that deforms has a bottom level of its own, refit to its deformed vertices in each frame
// that deforms it. The top level is built again in a frame whose instances changed, and is left as it is otherwise, so
// a frame of static instances does no work.
//
// Once in a frame for each graph, after the scene's mesh content is prepared (prRenderContentPrepare), the application
// prepares the ray scene (prRenderRaySceneFrame), which adds the frame's builds and refits to the graph and returns the
// scene's state for the frame. A pass that traces takes that state as a parameter, declares that it reads the scene,
// and gives its shaders the state's record (PrRenderRayRecord).
//
// A ray scene holds the scene's mesh content alone. A kind of content that would take part, such as a terrain, would
// give the ray scene bottom levels and instances of its own through its backend (pr/render_content_backend.h). No
// content does yet.
//
// Every call is made on the thread that builds frames.

#pragma once

#include "pr/base.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/render.h"
#include "pr/render_content.h"
#include "pr/render_ray_records.h"
#include "pr/render_scene.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A scene's ray scene.
typedef struct PrRenderRayScene PrRenderRayScene;

// Creates a ray scene of `scene`, which outlives it. Returns NotSupported for a renderer that keeps no data for rays
// (PrRenderOptions::rayTracing), and the device's failure if it cannot make the scene's pipelines. On failure, `*out`
// is null.
PrStatus prRenderRaySceneCreate(PrRender* render, PrRenderScene scene, PrRenderRayScene* PR_NULLABLE* PR_NONNULL out);

// Frees a ray scene. The device's work that uses it may still be running.
void prRenderRaySceneDestroy(PrRenderRayScene* PR_NULLABLE rays);

// A ray scene's state for one frame of one graph, in the graph's memory.
typedef struct PrRenderRayFrame {
    // What the frame's shaders read: the scene's top level or its buffer, its draws, and the scene's records.
    PrRenderRayRecord record;

    // The scene that the ray scene traces, whose draws (prRenderSceneDraws) are the ones that its hits name.
    PrRenderScene scene;

    // The device's top level, or none for a scene in buffers, and the buffer that holds the scene in buffers or the
    // draws of a device's scene.
    PrGpuGraphStructure top;
    PrGpuGraphBuffer data;

    // The scene's records, which a hit's surface is found from.
    PrGpuGraphBuffer instances;
    PrGpuGraphBuffer draws;
    PrGpuGraphBuffer parts;

    // The scene is the device's acceleration structures, which a pass traces with the libraries that pass shaders
    // compile for ray queries (pr_render_pass_shaders' RAYS).
    bool hardware;
} PrRenderRayFrame;

// Adds the frame's work on the ray scene to `graph`: the builds of the bottom levels of meshes that arrived, the refits
// of the instances that deform, and the build of the top level if an instance changed. Returns the scene's state for
// the frame, in the graph's memory. `meshes` is the frame state of the scene's mesh content, whose deformed vertices
// the refits read, or null for a scene that deforms nothing. The application calls it once in a frame for each graph
// that traces the scene, after the frame began (prRenderFrameBegin).
const PrRenderRayFrame* prRenderRaySceneFrame(PrRenderRayScene* rays, PrGpuGraph* graph,
    const PrRenderContentFrame* PR_NULLABLE meshes);

// Declares that a pass traces the frame's scene and reads the records of the hits' surfaces, in `accesses`: the shader
// reads of the stages that trace.
void prRenderRayFrameUse(const PrRenderRayFrame* frame, PrGpuGraph* graph, PrGpuGraphPass pass, PrGpuAccessFlags accesses);

// Binds the scene in buffers at the Buffer slot `slot` of the pass's pipeline, on a device without bindless, while the
// graph records the pass that traces. The pipeline declares the slot as PR_RENDER_SLOT_RAYS (pr/render_rays.slang).
void prRenderRayFrameBindSlots(const PrRenderRayFrame* frame, PrGpuGraph* graph, PrGpuCommands* commands, uint32_t slot);

// What a ray scene holds, as of its last frame.
typedef struct PrRenderRaySceneInfo {
    uint32_t instances;         // of the top level
    uint32_t bottoms;           // bottom levels: one for each mesh, and one for each instance that deforms
    uint32_t triangles;         // of the bottom levels
    uint64_t bytes;             // of the scene in buffers, or of the device's structures
    uint32_t builds;            // of the top level since the scene was created
    bool hardware;
} PrRenderRaySceneInfo;

// Returns what the ray scene holds.
PrRenderRaySceneInfo prRenderRaySceneInfo(const PrRenderRayScene* rays);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
