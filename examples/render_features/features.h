// The pages of the render features example: small procedural scenes, each of which shows one feature of lib/render and
// sweeps its parameters. A page is a function that fills a renderer with a world, from generated geometry and texels
// alone, so the example reads no file and runs on the web as it runs natively.

#pragma once

#include "pr/array.h"
#include "pr/gpu_graph.h"
#include "pr/render.h"
#include "pr/render_content.h"
#include "pr/render_environment.h"
#include "pr/render_probes.h"
#include "pr/render_rays.h"
#include "pr/render_resource.h"
#include "pr/render_scene.h"
#include "pr/span.h"

#include "examples/render_features/features_terrain.h"

PR_ASSUME_NONNULL_BEGIN

namespace render_features {

using namespace pr;

// The time, in seconds, at which a capture and the tests show every page, so that two of them show the same picture.
constexpr double kStillTime = 2.5;

struct World;

// Writes into an update what a page moves with time: the transforms, joints and morph weights of `World::moving` at
// `time` seconds.
typedef void (*WorldMove)(PrRenderUpdate* update, const World& world, double time);

// A page's world as one renderer holds it.
struct World {
    PrRenderScene scene{};
    PrRenderEnvironment environment{};

    // The light set of a page whose environment's image has a sun, which holds the sun's light and includes the scene's
    // lights, or none (worldLights).
    PrRenderScene lit{};
    PrRenderInstance screen{};      // the screen across the window of the sun's room, or none

    Array<PrRenderMesh> meshes;
    Array<PrRenderTexture> textures;
    Array<PrRenderMaterial> materials;
    PrVec3 target{0, 0.5f, 0};      // what the camera looks at
    float distance = 9;             // from where
    Array<PrRenderInstance> moving; // the instances that the page moves with time
    Array<PrRenderLight> lights;    // the lights that the page moves with time
    WorldMove PR_NULLABLE move = nullptr;
    PrRenderContent* PR_NULLABLE content = nullptr;     // the scene's mesh content
    Terrain* PR_NULLABLE terrain = nullptr;             // the page's terrain, beside its scene, or none

    // The objects of a page that sweeps a parameter, row by row, and the number to a row, or none: the middle of each,
    // its instance and its material. Each differs from the one before it in its row by the sweep.
    Array<PrVec3> cells;
    Array<PrRenderInstance> cellInstances;
    Array<PrRenderMaterial> cellMaterials;
    uint32_t columns = 0;

    // The box of a page that a probe volume lights, or none, and the volume that worldCreate makes for it where the
    // renderer keeps its meshes for rays and the device has bindless.
    bool probes = false;
    PrBox3 probeBox{};

    // The world's ray scene, which worldCreate makes for a page with a probe volume or for a world that is traced,
    // where the renderer keeps its meshes for rays.
    PrRenderRayScene* PR_NULLABLE rays = nullptr;
    PrRenderProbeVolume* PR_NULLABLE volume = nullptr;
};

// A page: its name, as --page takes it, what it shows, row by row, and the function that makes its world.
struct Page {
    PrStringView name;
    PrStringView text;
    void (*build)(PrRender* render, World* world);
};

// Returns the pages, in the order that they are shown.
Span<const Page> pages();

// Returns the index of the page of a name, or the number of pages if there is none.
uint32_t pageNamed(PrStringView name);

// Fills `render` with a page's world, and writes what names it to `out`. The renderer draws with the example's shader
// set (RenderFeaturesShaders.h), and `probes` are a probe volume's trace compiled with it. A world that is `traced` has
// a ray scene, whether or not its page has probes. A renderer on a new device is filled the same way.
void worldCreate(PrRender* render, const Page& page, const PrRenderProbeShaders* probes, bool traced, World* out);

// Adds the frame's update of the world's probe volume to `graph`, and returns the volume's state for the frame, or null
// for a world without one. `meshes` is the frame state of the world's mesh content, and `exposure` the view's.
const PrRenderProbeFrame* PR_NULLABLE worldProbes(PrRender* render, const World& world, PrGpuGraph* graph,
    const PrRenderContentFrame* meshes, float exposure);

// Returns the light set that lights a rasterizer's views of the world, and the environment that goes with it: the
// page's light set with the sun of its environment's image and the image's residual, or the scene's lights and its
// whole environment. A tracer that samples the environment takes the scene's lights and its whole environment.
PrRenderScene worldLights(const World& world);
PrRenderFrameEnvironment worldEnvironment(PrRender* render, const World& world);

// Shows a world at `time` seconds, in one update: the scene's time, which a material type may read, and what the page
// moves. A frame draws the materials at the time of the transforms.
void worldSetTime(PrRender* render, const World& world, double time);

// Appends the world's contents to `out`: its scene's mesh content, unless `withScene` is false, and its terrain for a
// page with one.
void worldContents(const World& world, bool withScene, Array<PrRenderContent*>* out);

// Returns the area of interest of the world's shadow besides its views': the sun's view of the terrain's square, whose
// pixels are those of a map of 2048 texels. A content whose detail follows the view prepares its detail for it too.
PrRenderArea worldShadowArea(const World& world);

// Destroys what worldCreate made in `render`.
void worldDestroy(PrRender* render, World* world);

} // namespace render_features

PR_ASSUME_NONNULL_END
