// Content is what a frame renderer draws, and a parameter of its frame. Each kind of content brings its geometry as
// Slang (pr/render_geometry.slang), and every renderer's passes are compiled for that geometry (GEOMETRY in
// pr_render_shaders). A renderer draws a content through the interface below, and does not know its kind. lib/render's
// mesh content, which draws a scene's instances of meshes, is one kind (pr/render_mesh_content.h). An application
// writes another kind with the backend header, pr/render_content_backend.h.
//
// Content works at three levels. A content (PrRenderContent) is the application's long-lived object, which it creates
// once and keeps as it keeps a renderer: a mesh content of a scene, a terrain. The data that it draws stays on the
// device from frame to frame. Once in a frame for each graph, when the application knows every area of interest of the
// frame (PrRenderArea), it prepares each content for the frame (prRenderContentPrepare): the content adds the frame's
// work that it needs to the graph, such as deforming meshes or choosing a terrain's detail, and returns its state for
// the frame (PrRenderContentFrame), in the graph's memory. The application hands the frame states to each renderer that
// draws the frame, so two renderers draw one content in one frame. For each view, a renderer asks the frame state to
// select what the view sees (prRenderContentSelect). For each pass of the view, it asks the view's state to declare
// what the pass reads and to issue the pass's draws.
//
// The shader is in charge. A content brings no pipelines, and knows nothing of a renderer's targets or uniforms. A pass
// gives the content a function that returns the pipeline of a draw, by the draw's geometry and its material's variant,
// and the renderer makes that pipeline with its own states, formats and uniforms. The content sets each draw's push
// data, which is its own (PrRenderDrawPush). It skips a draw that gets no pipeline, so a pass chooses what it draws by
// the pipelines that it gives.
//
// Each content orders its own blended draws, from the farthest to the nearest. A renderer draws its contents in the
// order of their array, so the blended draws of two contents are not ordered by depth against each other.
//
// Every call is made on the thread that builds frames.

#pragma once

#include "pr/base.h"
#include "pr/camera.h"
#include "pr/geom.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/render.h"
#include "pr/render_frame.h"
#include "pr/render_records.h"
#include "pr/render_scene.h"
#include "pr/render_shaders.h"
#include "pr/render_shadow.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A content: the application's long-lived object of one kind of content, such as a scene's meshes
// (prRenderMeshContentCreate).
typedef struct PrRenderContent PrRenderContent;

// A content's state for one frame of one graph, in the graph's memory (prRenderContentPrepare).
typedef struct PrRenderContentFrame PrRenderContentFrame;

// A content's state for one view of a renderer, in the graph's memory (prRenderContentSelect).
typedef struct PrRenderContentView PrRenderContentView;

// ---------------------------------------------------------------------------------------------------------------------
// Areas of interest

// A region of the world that a frame looks at, and how finely it looks: a camera's view, or a light's view of its
// shadow. A content whose detail depends on where the frame looks, such as terrain, prepares the frame's detail for
// every area. At a point, a pixel spans `pixelSize` meters or the point's distance from `eye` times `pixelSpread`,
// whichever is larger.
typedef struct PrRenderArea {
    PrRenderViewRecord view;    // the area's frustum, and the matrix of its view (prRenderViewRecordFromMatrix)
    PrVec3 eye;
    float pixelSpread;          // the angle that one pixel spans at the eye, in radians, or zero
    float pixelSize;            // the size of a pixel that does not grow with distance, in meters, or zero
} PrRenderArea;

// Returns the area that a camera's view of `extent` pixels sees.
PrRenderArea prRenderAreaFromCamera(const PrCamera* camera, PrUVec2 extent);

// Returns the area of a light's shadow map. `worldToLight` maps the world to the clip space of the light's view, and
// the area is the box that the clip space covers. Each of its pixels spans `pixelSize` meters, the width of a texel of
// the map.
PrRenderArea prRenderAreaFromLight(const PrMatrix4* worldToLight, float pixelSize);

// Returns the size of a pixel of an area at a point of the world, in meters.
float prRenderAreaPixelSize(const PrRenderArea* area, PrVec3 point);

// Returns true if a sphere of the world lies at least partly inside an area's frustum.
bool prRenderAreaSeesSphere(const PrRenderArea* area, PrVec3 center, float radius);

// ---------------------------------------------------------------------------------------------------------------------
// Contents

// Adds the content's work for the frame being built to `graph`, and returns the content's state for the frame, in the
// graph's memory. `areas` are every area of interest of the frame: its cameras' views, and the volumes of its lights'
// shadows. A content whose detail does not depend on where the frame looks, as a mesh content, reads none. The
// application calls it once in a frame for each graph that draws the content, after the frame began
// (prRenderFrameBegin), and hands the state to every renderer that draws the content in the graph.
PrRenderContentFrame* prRenderContentPrepare(PrRenderContent* content, PrGpuGraph* graph,
    const PrRenderArea* PR_NULLABLE areas, uint32_t areaCount);

// Frees a content. No graph that has not been recorded may hold a frame state of it.
void prRenderContentDestroy(PrRenderContent* PR_NULLABLE content);

// A view that a renderer asks a content to select its draws for. The content culls with the frustum of `area` and takes
// its detail from the area's pixels. A camera's view is its camera's area (prRenderAreaFromCamera). The light's view of
// the shadow is the shadow map's area (prRenderAreaFromLight), whose pixels are the map's texels: one map serves every
// camera of the frame, and a texel is the finest detail that it holds.
typedef struct PrRenderContentViewDesc {
    PrRenderArea area;
    uint32_t mask;              // the visibility bits of the instances that the view sees (PrRenderInstanceDesc)

    // The light's view of the shadow: it sees only what casts shadows, and no draw whose material reads the scene
    // behind it.
    bool casters;
} PrRenderContentViewDesc;

// What a content selected for a view. The renderer plans the view's passes from it.
typedef struct PrRenderContentViewInfo {
    uint32_t blended;           // its blended draws
    uint32_t behind;            // its draws whose material reads the scene behind it, which are blended

    // The kind of the geometry of its draws (PrRenderShaderSet::geometryKinds), and the words that its triangles read
    // (IRenderGeometryTriangles::triangleInputs), for a renderer that finds a pixel's triangle again.
    uint32_t kind;
    uint32_t words[4];
} PrRenderContentViewInfo;

// Selects what a renderer's view sees of a content, and adds the work that does it to `graph`. Returns the view's
// state, in the graph's memory, and writes what the view selected to `info`. A renderer calls it for each view that it
// draws, the light's view of the shadow among them.
PrRenderContentView* prRenderContentSelect(PrRenderContentFrame* frame, PrGpuGraph* graph,
    const PrRenderContentViewDesc* desc, PrRenderContentViewInfo* info);

// Declares the resources that a pass reads when it draws the content's view (prGpuGraphUseBuffer).
void prRenderContentUse(PrRenderContentView* view, PrGpuGraph* graph, PrGpuGraphPass pass);

// The draws of a content that a pass draws, by the alpha mode of their materials.
enum {
    PrRenderDrawCategory_Opaque,
    PrRenderDrawCategory_Mask,
    PrRenderDrawCategory_Blend,     // from the farthest to the nearest
};
typedef uint8_t PrRenderDrawCategory;

// What a content asks a pass's pipeline for: the draw's kind of geometry and its geometry in the renderer's shader set,
// its material's variant, and its way of culling. A pass that draws triangles reads only `kind` of the geometry.
typedef struct PrRenderPipelineRequest {
    uint32_t kind;
    uint32_t geometry;
    uint32_t variant;
    PrRenderDrawCullFlags cull;
} PrRenderPipelineRequest;

// What a pass gives a request. `pipeline` is the pass's pipeline for the draw, which the pass has made current with its
// own state, or none if the pass does not draw the draw. `slots` are the slots of the pipeline at which the content
// binds its records and its materials' textures on a device without bindless, and are null on a device with bindless.
// They are valid while the pass records.
typedef struct PrRenderPassPipeline {
    PrGpuPipeline pipeline;
    const PrRenderContentSlots* PR_NULLABLE slots;
} PrRenderPassPipeline;

// Returns the pipeline for a request. The pass makes it the current pipeline.
typedef PrRenderPassPipeline (*PrRenderPipelineFn)(void* PR_NULLABLE context, const PrRenderPipelineRequest* request);

// A pass that a renderer has opened. A content issues its draws into it while the graph records.
typedef struct PrRenderDrawPass {
    PrGpuGraph* graph;
    PrGpuPass* pass;
    PrRenderDrawCategory category;

    // The pass draws each draw's triangles, from vertex zero and without vertex or index buffers
    // (IRenderGeometryTriangles::triangleVertex).
    bool triangles;

    PrRenderPipelineFn pipeline;
    void* PR_NULLABLE context;

    // The scene behind the draws, or none. On a device without bindless, a material that reads it reads it through the
    // last of its texture slots (prRenderMaterialSlotsBind).
    PrGpuTexture behind;
    PrGpuSampler behindSampler;
} PrRenderDrawPass;

// Issues the view's draws of `pass->category` into the pass.
void prRenderContentDraw(PrRenderContentView* view, const PrRenderDrawPass* pass);

// Widens a box of a light's space so that it holds every part of the content that casts shadows. `toLight` maps the
// world to that space.
void prRenderContentBounds(PrRenderContentFrame* frame, const PrMatrix4* toLight, PrRenderShadowBounds* bounds);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
