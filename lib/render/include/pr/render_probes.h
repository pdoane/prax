// Probe volumes: a grid of probes over a box of the world, each of which holds the irradiance that arrives at it from
// every direction and the distances to the surfaces about it, updated by rays that a frame traces through a ray scene
// (pr/render_rays.h). A renderer reads a volume as the diffuse light of the points that it shades, and as what hides
// the environment from them (pr/render_surroundings.slang).
//
// The method is Majercik et al., "Dynamic Diffuse Global Illumination with Ray-Traced Irradiance Fields" (JCGT 2019),
// with the changes of Majercik et al., "Scaling Probe-Based Real-Time Dynamic Global Illumination for Production" (JCGT
// 2021): the self-shadow bias, the faster convergence of a texel whose light changed much, the relocation of probes out
// of geometry, and the classification of probes.
//
// The maps hold the irradiance linearly, without the perceptual encoding of the 2021 paper (section 4.2). The encoding
// blends the fifth root of the irradiance. The mean of the root of a noisy estimate is below the root of its mean, so a
// converged volume is darker than its rays by a part that grows with their noise. An exponential blend in the encoding
// also takes longer to rise toward a brighter value than toward a darker one. Against the path tracer, the matte
// surfaces of a closed room lit through a window were 23% to 33% dark after 160 updates of each probe with the
// encoding, and within 7% without it. The maps are 16-bit floats, which hold linear irradiance with the precision that
// the encoding gave 10-bit maps.
//
// A volume settles when it begins and when its light changes much: each frame then updates more of its probes, at a low
// hysteresis, until the measure of its convergence falls below a bound (prRenderProbeVolumeConvergence). Light that
// bounces n times reaches the probes after n updates. With the hysteresis h, an update moves a probe a part 1 - h of
// the way toward what its rays find. In a room whose surfaces return a part R of the light, each update then removes a
// part (1 - h)(1 - R) of what the probes lack: 1.2% at the usual hysteresis of 0.97 and R = 0.6, and 20% at 0.5.
//
// A volume is a retained object of the application's, as a ray scene is. Once in a frame for each graph, after the ray
// scene's frame step (prRenderRaySceneFrame), the application calls the volume's (prRenderProbeVolumeFrame), which adds
// the frame's update to the graph and returns the volume's state for the frame. The application passes the state to
// each frame renderer that draws with it. Nothing about a volume is detected or rebuilt implicitly: an application that
// moves the scene's static geometry begins the volume again (prRenderProbeVolumeReset).
//
// A volume's update traces rays from its probes, shades what each ray meets with the scene's own materials, lit by the
// light set with a shadow ray to each light, by the volume itself as it was before the update, which gives light that
// bounces more than once, and by its emission, and reads the environment where a ray meets nothing. Shading a surface
// away from its draw needs the vertices and the textures of its material, which only a device with bindless reaches, so
// a volume needs bindless. It traces the device's acceleration structures where the ray scene keeps them, and the scene
// in buffers otherwise.
//
// Several volumes may serve one frame: each is an object of its own, with its own update. A volume weighs itself to
// zero over its outer cells (renderProbeVolumeWeight), so volumes of several spacings around a camera, nested as a
// cascade, would blend from the densest outward. The renderers read one volume today.
//
// Every call is made on the thread that builds frames.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/geom.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/render.h"
#include "pr/render_frame.h"
#include "pr/render_probe_records.h"
#include "pr/render_rays.h"
#include "pr/render_scene.h"
#include "pr/render_shaders.h"
#include "pr/status.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A probe volume.
typedef struct PrRenderProbeVolume PrRenderProbeVolume;

// The volume's pass that calls a shader set's materials, compiled with one set by pr_render_probe_shaders
// (render_shaders.cmake): the trace of the probes' rays, for a device with bindless that traces the scene in buffers,
// and for one with ray queries. The structure is constant data of the program.
typedef struct PrRenderProbeShaders {
    const PrRenderShaderSet* set;
    PrByteView traceHandles;
    PrByteView traceRays;
} PrRenderProbeShaders;

// Where a volume's probes lie: `counts` probes along each axis, at least 2, `spacing` apart, from `origin`, the probe
// of the volume's smallest coordinates.
typedef struct PrRenderProbeVolumeDesc {
    PrVec3 origin;
    PrVec3 spacing;
    uint32_t counts[3];
} PrRenderProbeVolumeDesc;

// Returns a volume that covers `box`, with probes about `spacing` apart and at most `maxProbes` of them. The grid
// reaches at least one cell past the box on every side, so that the box lies within the volume's full weight. A face of
// the box lies between two planes of probes, not on one: the walls of a room fitted to its box would otherwise hold a
// plane of probes, which see the wall's front and back faces alike and are placed and classified by how the ray scene
// rounds. The spacing grows until the probes fit.
PrRenderProbeVolumeDesc prRenderProbeVolumeDescFromBox(PrBox3 box, float spacing, uint32_t maxProbes);

// The behaviors of a volume that its options turn on (PrRenderProbeOptions::flags).
enum {
    // Moves each new probe away from the back faces that it sees, out of geometry, and away from the front faces that
    // it nears (Majercik et al. 2021, section 5, Listing 4).
    PrRenderProbeFlag_Relocate = 1u << 0,

    // Turns a probe off once it is placed if it lies inside geometry, and puts it to sleep if no surface lies near it.
    // Neither traces rays, and neither lights a point (Majercik et al. 2021, section 6).
    PrRenderProbeFlag_Classify = 1u << 1,

    // Lowers a texel's hysteresis by 0.15 where its irradiance changed by more than a quarter, and to zero where it
    // changed by more than eight tenths (Majercik et al. 2021, section 4.3, Listing 3).
    PrRenderProbeFlag_FastConvergence = 1u << 2,

    // Settles the volume when it begins, and again when the magnitude of its residual rises past the options' bound:
    // until the volume converges, each frame updates settleBudget probes at settleHysteresis.
    PrRenderProbeFlag_Settle = 1u << 3,

    PrRenderProbeFlag_All = PrRenderProbeFlag_Relocate | PrRenderProbeFlag_Classify | PrRenderProbeFlag_FastConvergence |
        PrRenderProbeFlag_Settle,
};
typedef uint32_t PrRenderProbeFlags;

// How a volume updates and how a point reads it.
typedef struct PrRenderProbeOptions {
    uint32_t rays;              // traced from each probe that the frame updates; at most 512
    PrRenderProbeFlags flags;

    // The probes that a frame updates, which bounds its cost. The frame updates them in the order of their indices,
    // from where the frame before stopped, so every probe is updated once in each ceil(probes / budget) frames. A probe
    // that is off or asleep takes its place in the order and traces nothing. Zero updates every probe in every frame.
    uint32_t budget;

    // The weight of a map's old value in each update (Majercik et al. 2019, section 4.4, equation 1: alpha, from 0.85
    // to 0.98 in their results). An update of a new probe replaces its maps.
    float hysteresis;

    // How the volume settles (PrRenderProbeFlag_Settle): the probes that a frame updates, in the order that `budget`
    // follows, and the weight of a map's old value in each update. Zero updates every probe once in each frame. A
    // budget above the number of probes updates them in rounds, each of which updates a probe once.
    uint32_t settleBudget;
    float settleHysteresis;

    // The bounds on the magnitude of the mean residual (PrRenderProbeConvergence): below `converged`, a volume whose
    // probes are placed has converged, and above `unsettled`, a volume that had converged settles again.
    float converged;
    float unsettled;

    // The self-shadow bias, as a part of 0.75 times the smallest spacing (Majercik et al. 2021, equation 2: 0.3).
    float bias;

    // The exponent of the cosine that weighs each ray's distance into a texel of the depth map (Majercik et al. 2019,
    // section 4.4: the depth's "cosine-power lobe"), which sharpens the edges of what the map sees.
    float sharpness;

    // The share of a probe's rays that meet back faces, above which the probe is inside geometry (Majercik et al. 2021,
    // Listing 4: 0.25).
    float backfaceRatio;

    // The flags of a point's read (kPrRenderProbeNoVisibility and the others), each of which turns off one weight, for
    // measurement.
    uint32_t readFlags;

    uint32_t mask;              // the visibility bits of the instances that the rays see
} PrRenderProbeOptions;

// Returns 128 rays, every flag, every probe in every frame, a hysteresis of 0.97, a settling of every probe in every
// frame at a hysteresis of 0.5, bounds of 0.005 and 0.05 on the residual, the 2021 paper's bias of 0.3 and backface
// ratio of 0.25, a sharpness of 50, the full read, and rays that see every instance.
PrRenderProbeOptions prRenderProbeOptionsDefault(void);

// Creates a probe volume of `desc` for `render`, which outlives it, with `options`, or the defaults if it is null, and
// with `shaders`, which are compiled with the renderer's shader set, or with the ones compiled with the library's own
// set if it is null. Every probe begins new, with no light. Returns NotSupported on a device without bindless, Limit if
// the atlases do not fit the device's largest texture, and the device's failure otherwise. On failure, `*out` is null.
PrStatus prRenderProbeVolumeCreate(PrRender* render, const PrRenderProbeShaders* PR_NULLABLE shaders,
    const PrRenderProbeVolumeDesc* desc, const PrRenderProbeOptions* PR_NULLABLE options,
    PrRenderProbeVolume* PR_NULLABLE* PR_NONNULL out);

// Frees a volume. The device's work that uses it may still be running.
void prRenderProbeVolumeDestroy(PrRenderProbeVolume* PR_NULLABLE volume);

// Begins every probe again: new, at its place on the grid, with no light. The frames that follow place, classify and
// light the probes again, and the volume settles.
void prRenderProbeVolumeReset(PrRenderProbeVolume* volume);

// Settles the volume, as when it begins, without placing its probes again: for an application that knows that the light
// changed much, such as a light that switched on, before the measure shows it.
void prRenderProbeVolumeSettle(PrRenderProbeVolume* volume);

// What lights a frame's update of a volume.
typedef struct PrRenderProbeFrameDesc {
    const PrRenderRayFrame* rays;   // the ray scene, as prRenderRaySceneFrame returned it in this frame's graph

    // The light set, the environment that a ray reads where it meets nothing, or a black one if its cube is none, and
    // the frame's time in seconds.
    PrRenderScene lights;
    PrRenderFrameEnvironment environment;
    float time;

    // The exposure of the frame's views, by which an emission in a view's unit is taken to luminance
    // (PrRenderEmission).
    float exposure;
} PrRenderProbeFrameDesc;

// Returns a frame of no ray scene, no lights, a black environment and an exposure of 1.
PrRenderProbeFrameDesc prRenderProbeFrameDescDefault(void);

// A volume's state for one frame of one graph, in the graph's memory.
typedef struct PrRenderProbeFrame {
    PrRenderProbeRecord record;     // what a renderer's shaders read

    // The atlases and the probes' states, which a pass that reads the volume declares (prRenderProbeFrameUse).
    PrGpuGraphTexture irradiance;
    PrGpuGraphTexture depth;
    PrGpuGraphBuffer states;
} PrRenderProbeFrame;

// Adds the frame's update of the volume to `graph`, after the frame began (prRenderFrameBegin), and returns the
// volume's state for the frame, in the graph's memory. A frame without a ray scene updates nothing and returns the
// volume as it is. The application calls it once in a frame for each graph that reads the volume.
const PrRenderProbeFrame* prRenderProbeVolumeFrame(PrRenderProbeVolume* volume, PrGpuGraph* graph,
    const PrRenderProbeFrameDesc* desc);

// Declares that a pass reads the frame's volume, in `accesses`: the shader reads of the stages that read it.
void prRenderProbeFrameUse(const PrRenderProbeFrame* frame, PrGpuGraph* graph, PrGpuGraphPass pass, PrGpuAccessFlags accesses);

// What a volume holds.
typedef struct PrRenderProbeVolumeInfo {
    PrRenderProbeVolumeDesc desc;
    uint32_t probes;
    uint32_t budget;            // the probes that a frame updates once the volume has settled
    uint32_t updates;           // the rounds of updates since the volume began, several in a frame while it settles
    uint64_t bytes;             // of its atlases, its states and its rays
    PrGpuTexture irradiance;    // the atlases and the states, for tests and debug views
    PrGpuTexture depth;
    PrGpuBuffer states;
} PrRenderProbeVolumeInfo;

// Returns what a volume holds.
PrRenderProbeVolumeInfo prRenderProbeVolumeInfo(const PrRenderProbeVolume* volume);

// A measure of a volume's convergence, which each frame that updates the volume takes once its updates are done, over
// the latest update of each probe (PrRenderProbeState::residual). A measure is read back, so it arrives a few frames
// after the frame that took it.
//
// The residual of an update is the change that its rays asked of a probe's irradiance, as a part of what the probe
// held. Noise averages out of its mean over the probes, so the mean is near zero once the volume has converged. While
// the volume converges toward its light, the mean is the part by which the probes are short of the light of one more
// bounce. That part is (1 - R) times the part by which they are short of the converged light, where R is the part of
// the light that the scene's surfaces return to each other: large in a closed room of pale walls, and near 0 for a
// model in the open.
typedef struct PrRenderProbeConvergence {
    // The measures that arrived since the volume began, which a new measure increments, and zero before the first.
    uint64_t serial;

    uint32_t updates;           // the volume's rounds of updates when the measure was taken (PrRenderProbeVolumeInfo)
    uint32_t awake;             // the probes that light points
    uint32_t placing;           // the probes that are new, and are being placed
    float residual;             // the mean residual of the awake probes
    float spread;               // the mean magnitude of their residuals, which their noise keeps above zero

    // The volume settles now (PrRenderProbeFlag_Settle).
    bool settling;

    // The volume has converged. A volume that settles has converged once a measure ended its settling, while the latest
    // measure finds no probe being placed and a residual within the bound that settles it again. Any other volume has
    // converged while the latest measure finds no probe being placed and a residual within `converged`.
    bool converged;
} PrRenderProbeConvergence;

// Returns the latest measure of a volume's convergence since it began, with a serial of zero before the first.
PrRenderProbeConvergence prRenderProbeVolumeConvergence(const PrRenderProbeVolume* volume);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
