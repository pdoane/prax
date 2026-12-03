// What a frame renderer reads of a renderer (pr/render.h): the records and the device resources that a frame's passes
// draw from, and the passes that do not depend on how a view is drawn.
//
// A frame renderer is the function that adds the passes of a scene's views to a graph. The library adds none itself:
// the frame renderers are libraries of their own, built on this header, and an application writes one the same way. A
// frame renderer imports each buffer that its passes read into its graph, and hands the graph's buffer to the passes
// that use it. It packs what it reads here into the uniforms of its own shaders.
//
// Every call here is made on the thread that builds frames. What a call returns is as of the frame that began last
// (prRenderFrameBegin), and a pointer or a device resource that it returns is valid until the next frame begins.

#pragma once

#include "pr/base.h"
#include "pr/camera.h"
#include "pr/geom.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/render.h"
#include "pr/render_environment.h"
#include "pr/render_meter.h"
#include "pr/render_records.h"
#include "pr/render_resource.h"
#include "pr/render_scene.h"
#include "pr/render_shaders.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// The renderer's records

// The parts of every mesh, and of every deforming instance, by the index that a draw names (PrRenderDrawRecord::part),
// and the buffer that holds the same records on the device.
uint32_t prRenderPartCount(const PrRender* render);
const PrRenderPartRecord* PR_NULLABLE prRenderParts(const PrRender* render);
PrGpuBuffer prRenderPartBuffer(const PrRender* render);

// The material records, by material id, and the materials' buffer, which begins with them (PrRenderMaterialRecord). The
// count is one more than the largest id.
uint32_t prRenderMaterialRecordCount(const PrRender* render);
const PrRenderMaterialRecord* PR_NULLABLE prRenderMaterialRecords(const PrRender* render);
PrGpuBuffer prRenderMaterialBuffer(const PrRender* render);

// The bytes of the materials' buffer, as of the frame that began last: the records, and the textures and parameters at
// the offsets in bytes that the records name.
PrByteView prRenderMaterialBytes(const PrRender* render);

// The slots of a pass's pipeline at which a content binds what it draws on a device without bindless: the Buffer slots
// of the scene's instances, draws and parts (pr/render_scene.slang), and the Texture slots that the pass gives a draw's
// material (pr/render_material.slang). A renderer fills them from the constants that its pipelines' shaders declare the
// slots at. The renderer binds every other resource that its pipelines read, such as the materials' buffer, the lights,
// the shadow map, the environment and the tables.
typedef struct PrRenderContentSlots {
    uint32_t instances;
    uint32_t draws;
    uint32_t parts;

    // The material's texture slots, at most kPrRenderMaterialMaxTextureSlots, by the material's slot.
    uint32_t materialTextureCount;
    uint32_t materialTextures[kPrRenderMaterialMaxTextureSlots];
} PrRenderContentSlots;

// The textures that a draw of a material binds on a device without bindless. A pass binds the first of either list at
// the material's texture slots (PrRenderContentSlots).
typedef struct PrRenderMaterialSlots {
    uint32_t textureCount;      // the textures that the material's type declares

    // The textures by the type's index, which a pass that gives the material a slot for each of the type's textures
    // binds. Past the type's textures they are white.
    PrGpuTexture textures[kPrRenderMaterialMaxTextureSlots];
    PrGpuSampler samplers[kPrRenderMaterialMaxTextureSlots];

    // The different textures that the material names, in the order of their first indices
    // (PrRenderMaterialTextureRecord::slot), which a pass that gives the material fewer slots binds. Past them they are
    // white.
    PrGpuTexture named[kPrRenderMaterialMaxTextureSlots];
    PrGpuSampler namedSamplers[kPrRenderMaterialMaxTextureSlots];

    // The material reads the scene behind its surfaces from the last slot that a pass gives it, which the pass binds.
    bool readsBehind;
} PrRenderMaterialSlots;

// Returns the slots of a material, or null on a device with bindless and for an id that names no material.
const PrRenderMaterialSlots* PR_NULLABLE prRenderMaterialSlots(const PrRender* render, PrRenderMaterial material);

// Binds a material's textures for the draws that follow in a pass, at the material's texture slots of the pass's
// pipeline, on a device without bindless. A material that reads the scene behind its surfaces reads it from the last of
// them, where `behind` is bound if it is not none. Does nothing on a device with bindless, whose `slots` are null, or
// for an id that names no material.
void prRenderMaterialSlotsBind(const PrRender* render, PrGpuCommands* commands,
    const PrRenderContentSlots* PR_NULLABLE slots, PrRenderMaterial material, PrGpuTexture behind,
    PrGpuSampler behindSampler);

// Unbinds what prRenderMaterialSlotsBind bound at `slots`, so that a later pass may write the textures. Does nothing on
// a device with bindless, whose `slots` are null.
void prRenderMaterialSlotsUnbind(PrGpuCommands* commands, const PrRenderContentSlots* PR_NULLABLE slots);

// Returns the texture that holds the tables of the renderer's shader set (pr/render_table.slang).
PrGpuTexture prRenderTableTexture(const PrRender* render);

// ---------------------------------------------------------------------------------------------------------------------
// A scene's records

// Returns true if the scene exists.
bool prRenderSceneExists(const PrRender* render, PrRenderScene scene);

// The scene's instance records, by instance id, and the buffer that holds them on the device. The count is one more
// than the largest id. A pass of the application's that writes instances on the GPU imports the buffer into its graph
// before the passes that draw the scene. What is decided on the CPU, such as the order of blended draws, follows the
// transforms set through updates, not those that a pass writes.
uint32_t prRenderSceneInstanceRecordCount(const PrRender* render, PrRenderScene scene);
const PrRenderInstanceRecord* PR_NULLABLE prRenderSceneInstanceRecords(const PrRender* render, PrRenderScene scene);
PrGpuBuffer prRenderSceneInstanceBuffer(const PrRender* render, PrRenderScene scene);

// The ways of culling a draw's faces, the alpha modes, and the buckets that a scene's draws are sorted into. A draw's
// bucket is its material's alpha mode (kPrRenderMaterialOpaque, Mask or Blend) times kPrRenderDrawCullCount, plus its
// way of culling: PrRenderDrawCullFlags. A draw whose material reads the scene behind it is in a bucket of the blended
// mode.
enum {
    PrRenderDrawCullFlag_Mirrored = 1u << 0,     // front faces run clockwise, as a mirrored instance's do
    PrRenderDrawCullFlag_DoubleSided = 1u << 1,  // no face is culled
};
typedef uint32_t PrRenderDrawCullFlags;
enum {
    kPrRenderDrawCullCount = 4,
    kPrRenderDrawAlphaCount = 3,
    kPrRenderDrawBucketCount = kPrRenderDrawAlphaCount * kPrRenderDrawCullCount,
};

// A scene's draws: one for each part of each instance whose mesh has data.
typedef struct PrRenderSceneDraws {
    // The draws in the order of their buckets, and within a bucket in the order of their materials' variants, so that a
    // pass with a pipeline for each variant changes its pipeline once for each variant that a bucket holds. The buffer
    // holds the same records on the device.
    const PrRenderDrawRecord* PR_NULLABLE draws;
    uint32_t count;
    PrGpuBuffer buffer;

    // The index of each bucket's first draw, and after the last bucket the number of draws.
    uint32_t bucketFirst[kPrRenderDrawBucketCount + 1];     // by bucket

    uint32_t behindCount;       // the draws whose material reads the scene behind it
} PrRenderSceneDraws;

// Returns the scene's draws, or none for a scene that does not exist.
PrRenderSceneDraws prRenderSceneDraws(const PrRender* render, PrRenderScene scene);

// A scene's lights as a frame reads them: a light set. The scene keeps its lights' records in a buffer on the device,
// which it uploads again only when a light changes, and a frame renderer reads them there by the buffer's handle. Its
// lights are in the order of their ids. The same records, and the lights as they were set, are on the CPU, where a
// renderer chooses the light of its shadow. Any scene is a light set: a scene of lights alone lights another scene's
// contents.
typedef struct PrRenderFrameLights {
    PrGpuBuffer buffer;         // the records (PrRenderLightRecord), with room for one at least
    uint32_t count;
    const PrRenderLightDesc* PR_NULLABLE lights;
    const PrRenderLightRecord* PR_NULLABLE records;

    // The index of the first directional light that casts shadows, which casts the frame's shadow, or kPrRenderNoLight.
    uint32_t shadowCaster;

    // The lights that have an area (PrRenderLightKind_Sphere and the kinds after it).
    uint32_t areaCount;
} PrRenderFrameLights;

// Returns a scene's lights as of the frame that began last. A scene that does not exist has no lights and no buffer.
PrRenderFrameLights prRenderSceneFrameLights(const PrRender* render, PrRenderScene scene);

// The specializations of a frame renderer's passes that shade lights. Each pass that shades a point by its lights has
// an entry point for each class, which shades exactly what the general one does for the frames that the class takes,
// compiled without the code that those frames never reach. A renderer draws a frame with the smallest class that takes
// it (prRenderShadingClass).
typedef enum PrRenderShadingClass {
    PrRenderShadingClass_General,   // every frame
    PrRenderShadingClass_Punctual,  // a frame whose lights have no area
    PrRenderShadingClass_Count,
} PrRenderShadingClass;

// Returns the smallest class of shading that takes a frame lit by `lights`.
PrRenderShadingClass prRenderShadingClass(const PrRenderFrameLights* lights);

// Returns a light as the shaders read it.
PrRenderLightRecord prRenderLightRecordFromDesc(const PrRenderLightDesc* desc);

// Returns the scene's time, in seconds (prRenderSceneTimeSet).
float prRenderSceneTime(const PrRender* render, PrRenderScene scene);

// An environment as a frame is lit by it: what the shaders light surfaces and draw the background with
// (pr/render_environment.slang), with its turn and its intensity applied. A frame renderer takes one as a parameter of
// its frame.
typedef struct PrRenderFrameEnvironment {
    // The cube of the environment's radiance, filtered for a rougher surface at each level, the sampler that it is read
    // through, and its number of levels. A black environment's is a black cube of one level.
    PrGpuTexture cube;
    PrGpuSampler sampler;
    uint32_t levels;

    PrVec3 scale;               // the factor that scales the cube's radiance, by channel

    // The rows of the turn that maps the world's directions to the cube's.
    PrVec3 toEnvironment[3];

    // The diffuse light, as the coefficients of spherical harmonics of bands 0, 1 and 2, in the world's directions.
    PrVec3 irradiance[kPrRenderEnvironmentHarmonics];

    // The sun's disc: the unit direction toward its middle, the sine of its angular radius, which is zero for an
    // environment without a sun, and its radiance.
    PrVec3 sunDirection;
    float sunSine;
    PrVec3 sunRadiance;

    // The distribution by which a tracer samples the environment's directions (PrRenderEnvironmentRecord::sampling),
    // and its cells along an edge of a face, or none and zero for a black environment.
    PrGpuBuffer sampling;
    uint32_t samplingCells;
} PrRenderFrameEnvironment;

// Returns the whole environment of a scene as a frame is lit by it, with the scene's turn and scale
// (PrRenderSceneEnvironment). A scene without an environment, or with one whose light has not arrived, has a black one.
PrRenderFrameEnvironment prRenderSceneFrameEnvironment(const PrRender* render, PrRenderScene scene);

// Returns `part` of `environment` as a frame is lit by it, with its turn and scale, as prRenderSceneFrameEnvironment
// returns a scene's whole environment. An environment whose light has not arrived is black.
PrRenderFrameEnvironment prRenderFrameEnvironmentFromScene(const PrRender* render,
    const PrRenderSceneEnvironment* environment, PrRenderEnvironmentPart part);

// Returns a black environment, which lights nothing and is a black background: a black cube of one level.
PrRenderFrameEnvironment prRenderFrameEnvironmentBlack(const PrRender* render);

// ---------------------------------------------------------------------------------------------------------------------
// What the shader functions take

// Returns the view of the matrix that maps the world to a view's clip space: its rows, and the planes of the frustum in
// which clip space holds a point, whose x and y lie within its w of zero, and whose z lies between zero and its w.
PrRenderViewRecord prRenderViewRecordFromMatrix(const PrMatrix4* worldToClip);

// Returns a camera that draws a target of `extent` pixels, whose color is exposed by `exposure`.
PrRenderCameraRecord prRenderCameraRecordFromCamera(const PrCamera* camera, PrUVec2 extent, float exposure);

// Returns an environment as the shaders read it.
PrRenderEnvironmentRecord prRenderEnvironmentRecordFromFrame(const PrRenderFrameEnvironment* environment);

// ---------------------------------------------------------------------------------------------------------------------
// Passes that every frame renderer shares

// Adds the passes that read a view's color into a meter (pr/render_meter.h). `color` has `extent` pixels and was
// exposed by `exposure`. The passes are recorded whether or not another pass reads the color. Does nothing for a meter
// that does not exist.
void prRenderMeterAdd(PrRender* render, PrGpuGraph* graph, PrRenderMeter meter, PrGpuGraphTexture color, PrUVec2 extent,
    float exposure);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
