// 3D rendering as a library of parts: meshes, textures, materials and environments on a GPU device, scenes of instances
// and lights that refer to them, the shaders' functions, and the passes that do not depend on how a view is drawn. The
// passes that draw a view are a frame renderer's, a library of its own on pr/render_frame.h, which adds them to the
// application's render graph (pr/gpu_graph.h).
//
// The application owns its frame. Each frame it begins the renderer's frame (prRenderFrameBegin) and its graph, adds
// the passes of each view through a frame renderer, adds passes of its own, and records the graph. The renderer owns no
// window, swap chain or camera controls, and no model of the application's data: a scene is flat records in world
// space, which a producer writes.
//
// Everything is named by a small integer id, as lib/gpu names its resources. Zero is none. An id stays valid until its
// object is destroyed or removed, and names a later object only after that.
//
// Rendering never waits. A mesh, a texture, a material or an environment may be referenced as soon as it is created,
// before its data is set. An instance whose mesh has no data is not drawn, a texture without data reads as the value
// that the material's type declares for it, a material that is not set is a neutral one, and an environment without
// data is black. Populating an empty renderer piece by piece is therefore the one path for start-up, for streaming, and
// for recovery after a device is lost: the application makes a renderer on the new device and fills it again.
//
// Threads: creating, setting and destroying meshes, textures, materials, environments and scenes is thread-safe, and so
// are beginning and committing updates. One thread at a time fills an update. One thread at a time builds frames: it
// begins them, adds their passes, and calls the queries that say so. What other threads set and commit takes effect
// when a frame begins, whole.
//
// A mesh may have a skin and morph targets, and an instance of it a pose (pr/render_scene.h). The frame then deforms
// the instance's vertices on the GPU, in a compute pass that the scene's mesh content adds as it is prepared for a
// frame, before the passes that draw the scene (prRenderContentPrepare, pr/render_mesh_content.h).
//
// The records on the GPU, a mesh's geometry and the shaders' functions are published for an application's own shaders
// (pr/render_records.h, pr/render_*.slang).

#pragma once

#include "pr/base.h"
#include "pr/gpu.h"
#include "pr/render_shaders.h"
#include "pr/render_sun.h"
#include "pr/status.h"
#include "pr/task.h"
#include "pr/texture_cache.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Renderers

// A renderer on one device: its shaders and pipelines, its meshes, textures and materials (pr/render_resource.h), its
// environments (pr/render_environment.h), and its scenes (pr/render_scene.h).
typedef struct PrRender PrRender;

// The default and the largest width of a face of an environment's cube, in texels.
enum {
    kPrRenderEnvironmentDefaultSize = 256,
    kPrRenderEnvironmentMaxSize = 2048,
};

// What a renderer keeps of its meshes for ray scenes (pr/render_rays.h).
enum {
    PrRenderRayTracing_None,        // nothing, and the renderer makes no ray scene
    PrRenderRayTracing_Auto,        // the device's ray queries where it has them, and trees in buffers otherwise
    PrRenderRayTracing_Software,    // trees in buffers on every device, which shaders traverse
};
typedef uint8_t PrRenderRayTracing;

// The texture slots that the shipped frame renderers' passes give a material on a device without bindless: the forward
// renderer's.
enum { kPrRenderMaterialDefaultTextureSlots = 9 };

// How a renderer is created.
typedef struct PrRenderOptions {
    // What the renderer keeps for ray scenes. A tree in buffers costs a build on the CPU when a mesh's data is set, and
    // memory beside the mesh's.
    PrRenderRayTracing rayTracing;

    // The width in texels of a face of the cube that holds an environment made from an equirectangular image or from a
    // sky, at most kPrRenderEnvironmentMaxSize. Zero means kPrRenderEnvironmentDefaultSize.
    uint32_t environmentSize;

    // How the renderer finds the sun of each environment that it makes from an image or from a cube's faces
    // (prRenderSunFind), which prRenderCreate copies. The environment then holds its light without the sun beside its
    // whole light (PrRenderEnvironmentPart). Null means prRenderSunOptionsDefault, and a largest radius of 0 finds no
    // sun.
    const PrRenderSunOptions* PR_NULLABLE sun;

    // The material types and the shading models that the renderer draws with, which outlive it. Null means the
    // library's own (prRenderShaderSetLibrary). An application builds a set with its own types and models with
    // pr_render_shaders (pr/render_shaders.h).
    const PrRenderShaderSet* PR_NULLABLE shaders;

    // What fills each table that the application's shader set declares (pr/render_shaders.h): `tableCount` sources, one
    // for each table of the set but the library's own. prRenderCreate calls each source's function and keeps nothing of
    // the array.
    const PrRenderTableSource* PR_NULLABLE tables;
    uint32_t tableCount;

    // The cache that realizes the textures set from sources (prRenderTextureSetSource). It is on the renderer's device
    // and outlives the renderer. A program gives every consumer on the device one cache, so an image that a material
    // and a drawing sample alike is one texture. Null means a cache of the renderer's own, which runs its realizations
    // on `tasks`.
    PrTextureCache* PR_NULLABLE textures;

    // Runs the reads of the environments set from sources (prRenderEnvironmentSetSource), and outlives the renderer.
    // Without it, a read begins on the thread that sets the source.
    PrTaskPool* PR_NULLABLE tasks;

    // The texture slots that the passes which draw the renderer's materials give a material on a device without
    // bindless, at most kPrRenderMaterialMaxTextureSlots, which prRenderMaterialTextureLimit reports. Each pass samples
    // as many as its own pipeline gives (pr/render_material.slang), whatever this says. Zero means
    // kPrRenderMaterialDefaultTextureSlots.
    uint32_t materialTextureSlots;
} PrRenderOptions;

// Returns the default options: nothing kept for rays, environments of kPrRenderEnvironmentDefaultSize, the default
// search for their suns, the library's own shader set, a cache of the renderer's own, no task pool, and
// kPrRenderMaterialDefaultTextureSlots.
PrRenderOptions prRenderOptionsDefault(void);

// Creates a renderer on `device`, which is ready and outlives it. A null `options` means the defaults. Returns
// NotSupported if the device takes none of the renderer's shaders, and the status of the device's failure if it cannot
// make what the renderer needs, such as Lost. On failure, `*out` is null.
PrStatus prRenderCreate(PrGpuDevice* device, const PrRenderOptions* PR_NULLABLE options,
    PrRender* PR_NULLABLE* PR_NONNULL out);

// Frees the renderer and everything made with it. The device's work that uses it may still be running. No update of its
// scenes may be open.
void prRenderDestroy(PrRender* PR_NULLABLE render);

// Returns the device that the renderer was created on.
PrGpuDevice* prRenderDevice(const PrRender* render);

// Returns the shader set that the renderer draws with.
const PrRenderShaderSet* prRenderShaderSet(const PrRender* render);

// The numbers of a renderer's objects that hold an id: those created, less those whose destruction a frame has applied.
// An application that loads and unloads content checks with them that it frees what it creates.
typedef struct PrRenderInfo {
    uint32_t meshCount;
    uint32_t textureCount;
    uint32_t materialCount;
    uint32_t environmentCount;
    uint32_t sceneCount;
} PrRenderInfo;

// Returns the numbers of the renderer's objects. May be called from any thread.
PrRenderInfo prRenderInfo(const PrRender* render);

// Begins a frame. Everything that was set and committed before the call takes effect: the frame's passes draw it. The
// renderer uploads what changed, and keeps nothing of the frame: the passes that read it are added to the application's
// graph after the call (pr/render_frame.h).
//
// Several graphs may draw one renderer, such as the graphs of several windows. Each graph draws the renderer as the
// last prRenderFrameBegin before the graph was built left it. A graph is built and submitted with no begin between: a
// begin uploads the records that the graph's draws read, and a graph submitted after another begin would read records
// that its draws were not built for. So an application either begins once and then builds and submits every graph of
// the frame, or begins before each graph. Changes that commit between two begins reach only the graphs built after the
// second. Each begin moves the instances' previous transforms, so a pass that reads motion compares two begins, not two
// frames of one window.
void prRenderFrameBegin(PrRender* render);

// Returns a number that grows each time a frame begins that applies a change: a resource set, created or destroyed, a
// texture's or an environment's data that arrived, or a scene's committed update. A renderer that keeps a result across
// frames, such as a tracer's accumulation, starts it again when the number changes. Called on the thread that builds
// frames.
uint64_t prRenderRevision(const PrRender* render);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
