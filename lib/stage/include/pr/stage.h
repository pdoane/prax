// Stages: the presentation of one or a few models. A stage holds the policy that a model viewer, a product page and an
// editor's preview share: what the models stand on, what lights them, how they are exposed, and the sphere that frames
// them.
//
// A stage hands values to the application, and the application passes them to a frame renderer. Each frame it gives
// what a renderer's description takes: the light set, the environment, the time, the view's exposure and a probe volume
// (PrStageFrame). It keeps two things of its own in the application's scene: the ground, an instance that receives the
// sun's shadow, and the sky's sun, a light beside the lights that the assets add. The sun that an environment's image
// holds is a light of a scene of the stage's own, which includes the application's scene's lights. The ground is in the
// scene of the models, so the scene's one mesh content draws it with them, and the shadow map covers both. The scene is
// the light set, so a renderer reads every light of it from the scene's buffer.
//
// Where the renderer keeps its meshes for rays (PrRenderOptions::rayTracing), a stage keeps a ray scene of its scene,
// and gives its frame state to the application, for a renderer's traced shadows and for the path tracer. It lights what
// it presents with a probe volume fitted to it, where the device has bindless too (pr/render_probes.h). The volume
// gives the indirect light that the scene's surfaces bounce, and hides the environment from what the scene encloses,
// such as the inside of a room. The stage fits the volume again whenever the sphere changes.
//
// A stage knows no camera and no input. It gives the sphere of what it presents, and a revision that changes with the
// sphere, so a camera controller fits the sphere again (pr/camera_orbit.h).
//
// Threads: one thread at a time calls a stage, the thread that builds frames.

#pragma once

#include "pr/base.h"
#include "pr/geom.h"
#include "pr/gpu_graph.h"
#include "pr/model.h"
#include "pr/render.h"
#include "pr/render_content.h"
#include "pr/render_frame.h"
#include "pr/render_meter.h"
#include "pr/render_probes.h"
#include "pr/render_rays.h"
#include "pr/render_scene.h"
#include "pr/texture.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A presentation of placements of models in a scene.
typedef struct PrStage PrStage;

// The part of the light that the ground reflects by default, and that the sky's own ground reflects, so the ground goes
// on to the horizon. It is a light, neutral floor, as pale concrete is, so a shadow on it stays above the darkest
// tones.
PR_CONSTANT float kPrStageGroundAlbedo = 0.5f;

// What lights the placements.
enum {
    PrStageEnvironment_Auto,        // an asset's environment, else the stage's if no asset brings lights, else none
    PrStageEnvironment_Asset,       // the environment of the first placement that brings one
    PrStageEnvironment_Stage,       // the stage's own: the sky and its sun, or the source that the stage was given
    PrStageEnvironment_None,
    PrStageEnvironment_Count,
};
typedef uint8_t PrStageEnvironment;

// How the view is exposed.
enum {
    PrStageExposure_Auto,           // as an incident-light meter at the sphere's center reads the frame's light
    PrStageExposure_Meter,          // as the view's image meters, from the stage's meter (prStageSetMeter)
    PrStageExposure_Manual,         // at PrStageLighting::ev100
    PrStageExposure_Count,
};
typedef uint8_t PrStageExposure;

// The unit of the emission of the models' materials.
enum {
    PrStageEmission_Auto,           // nits if an asset brings light of its own, else the display's white
    PrStageEmission_Luminance,
    PrStageEmission_Display,
    PrStageEmission_Count,
};
typedef uint8_t PrStageEmission;

// The sources of a stage's light, which a view that measures what each lights leaves out (PrStageLighting::excluded).
// The models' emission is no flag: a frame that leaves out every flag is lit by the emission alone.
enum {
    PrStageSourceFlag_Lights = 1u << 0,         // the assets' lights
    PrStageSourceFlag_Sun = 1u << 1,            // the sky's sun, or the sun that the renderer finds in an image
    PrStageSourceFlag_Environment = 1u << 2,    // the environment, or its residual where its sun is a light
};
typedef uint8_t PrStageSourceFlags;

// How a stage lights and exposes what it presents.
typedef struct PrStageLighting {
    PrStageEnvironment environment;
    float environmentStops;         // scales the environment, and the sky's sun, by a power of two
    float lightStops;               // scales the assets' lights by a power of two
    PrStageEmission emission;
    PrStageExposure exposure;
    float ev100;                    // of a Manual exposure
    bool probes;                    // lights with a probe volume where the renderer and the device allow one

    // Lights with the sun that the renderer finds in the environment's image as a directional light that casts the
    // shadows, and with the environment's residual (PrRenderEnvironmentPart), where the environment has such a sun.
    bool environmentSun;

    // The sources that light nothing, for a view of the light of the others. A light that is left out stays in the
    // light set with no light, and an environment that is left out is black. A frame that leaves out the sun or the
    // environment gives a tracer the light set and the environment that it gives a rasterizer, since the sun can be
    // left out of the light set alone (PrStageFrame::tracedLights).
    PrStageSourceFlags excluded;
} PrStageLighting;

// Returns lighting that follows what the assets bring, unscaled, exposed by the light, at a manual EV100 of 15, with a
// probe volume and the environment's sun as a light.
PrStageLighting prStageLightingDefault(void);

// How a stage is made.
typedef struct PrStageDesc {
    PrVec3 toSun;                   // toward the sky's sun, of any length above zero
    bool showsGround;
    float groundAlbedo;             // the part of the light that the ground and the sky's ground reflect

    // The trace of the probe volume compiled with the renderer's shader set, or null for the library's own set
    // (prRenderProbeVolumeCreate).
    const PrRenderProbeShaders* PR_NULLABLE probeShaders;
} PrStageDesc;

// Returns a stage whose sun is high toward +x and +z, with a ground of kPrStageGroundAlbedo.
PrStageDesc prStageDescDefault(void);

// Creates a stage of the placements in `scene` of `render`. The stage adds its ground's instance to the scene. A null
// `desc` means the defaults.
PrStage* prStageCreate(PrRender* render, PrRenderScene scene, const PrStageDesc* PR_NULLABLE desc);

// Removes the ground and the sun from the scene, and frees the stage. The placements stay.
void prStageDestroy(PrStage* PR_NULLABLE stage);

// Present a placement, or stop presenting it. A placement outlives its presentation.
void prStageAdd(PrStage* stage, PrModelPlacement* placement);
void prStageRemove(PrStage* stage, PrModelPlacement* placement);

// Set and return how the stage lights and exposes what it presents.
void prStageSetLighting(PrStage* stage, const PrStageLighting* lighting);
PrStageLighting prStageLighting(const PrStage* stage);

// Returns the environment that the stage's lighting chooses now, which resolves Auto, and the unit of emission.
PrStageEnvironment prStageEnvironment(const PrStage* stage);
PrRenderEmission prStageEmission(const PrStage* stage);

// Lights the stage's own environment with the radiance of `source` in place of the sky, which has no sun. A null source
// returns to the sky. The renderer reads the source later (prRenderEnvironmentSetSource).
void prStageSetEnvironment(PrStage* stage, const PrTextureSource* PR_NULLABLE source);

// Shows the ground, or hides it.
void prStageSetGround(PrStage* stage, bool shows);

// Gives the stage the meter that reads the view's image, for an exposure of Meter. The application adds the meter's
// pass to each frame (prRenderMeterAdd). Zero is no meter.
void prStageSetMeter(PrStage* stage, PrRenderMeter meter);

// Follows the placements: frames them once their models are described, puts the ground under them, gives their models
// the unit of emission and their lights the lighting's scale, puts the sky's sun in the scene while the sky lights the
// stage, and moves a metered exposure toward its reading by `seconds`. Called each frame after the models' updates,
// before the frame begins (prRenderFrameBegin), when what it sets takes effect.
void prStageUpdate(PrStage* stage, float seconds);

// What a frame renderer's description takes from a stage for one frame.
typedef struct PrStageFrame {
    // The light set: the stage's scene, whose lights the assets add, and the sky's sun, which casts the shadows. Where
    // the stage lights with the environment's sun (PrStageLighting::environmentSun), it is a scene of the stage's own
    // that holds the sun's light and includes the lights of the stage's scene (prRenderSceneIncludeLights).
    PrRenderScene lights;

    // The environment: its residual where the light set holds its sun, and its whole light otherwise.
    PrRenderFrameEnvironment environment;

    // What a tracer that samples the environment by its light takes (pr/render_pathtrace.h): the stage's scene, without
    // the environment's sun, and the whole environment. They are `lights` and `environment` while the stage lights with
    // no environment's sun. A tracer given the light set and the residual would see the sun as a disc of even radiance
    // in place of the image's own pixels.
    PrRenderScene tracedLights;
    PrRenderFrameEnvironment tracedEnvironment;

    float time;                     // the scene's time, in seconds
    float ev100;                    // the view's exposure value
    float exposure;                 // the view's exposure factor (prRenderExposureFromEv100)

    // The probe volume that lights the frame, in the graph's memory, or null where the lighting turns it off or the
    // renderer and the device allow none.
    const PrRenderProbeFrame* PR_NULLABLE probes;

    // The ray scene of the stage's scene in the frame (prRenderRaySceneFrame), or null where the renderer keeps no
    // meshes for rays.
    const PrRenderRayFrame* PR_NULLABLE rays;
} PrStageFrame;

// Writes what the frame takes to `out`, and adds the frame's work on the ray scene and the update of the probe volume
// to `graph`. `meshes` is the frame state of the scene's mesh content, whose deformed vertices the rays meet, or null
// for a scene that deforms nothing. Called once in a frame for each graph, after prRenderFrameBegin and after the mesh
// content is prepared.
void prStageFrame(PrStage* stage, PrGpuGraph* graph, const PrRenderContentFrame* PR_NULLABLE meshes, PrStageFrame* out);

// What a stage's probe volume holds, the probes that each frame updates, and the latest measure of its convergence.
typedef struct PrStageProbeInfo {
    bool active;                    // the stage lights with a volume
    PrRenderProbeVolumeInfo volume;
    PrRenderProbeConvergence convergence;
} PrStageProbeInfo;

// Returns what the stage's probe volume holds, or an inactive one.
PrStageProbeInfo prStageProbeInfo(const PrStage* stage);

// Returns true while the stage's light changes by itself, so that a view that draws on demand draws again: while a
// metered exposure moves toward its reading, and while the probe volume has not converged
// (prRenderProbeVolumeConvergence).
bool prStageAdapting(const PrStage* stage);

// Writes the sphere that holds what the stage presents through every animation of its placements. Returns false, with a
// unit sphere at the origin, before any placement's model is described.
bool prStageSphere(const PrStage* stage, PrSphere* out);

// Returns a number that changes whenever the sphere does.
uint64_t prStageRevision(const PrStage* stage);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
