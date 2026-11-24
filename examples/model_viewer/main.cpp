// The model viewer: a browser of glTF files, each drawn by lib/render, through lib/model, with lib/draw's text over it
// in one frame.
//
// From a file's path to a lit model in a window takes three steps. A stage (viewer_stage.h) reads the file and makes a
// model and a placement of it, then populates a renderer with the model and puts the placement in a scene, and addView
// here draws the scene each frame. The list (viewer_list.h) finds the files, and the overlay (viewer_overlay.h) says
// where the viewer is among them. The rest of this file is the window: its device, its camera and its keys.
//
// No step makes a frame wait. A thread reads the file of the model that the user chose while the window draws the model
// before it, and the new model takes its place once its meshes have loaded. Its textures appear as they arrive, and the
// overlay shows how far it has come. A model that the user steps past before it arrives is abandoned, so holding a key
// down runs through the list. A lost device costs the window its renderer and nothing else: the stages enter a renderer
// on the new device, and the placement keeps its animation.
//
// Left and Right step to the model before and after, Page Up and Page Down step by ten, and Home and End go to the ends
// of the list. Tab lists the models around the current one. A model file or a directory dropped on the window joins the
// list and is shown. Dragging turns the camera about the model, and scrolling moves it nearer or farther. C steps
// through the orbit camera and the model's own cameras, A through the model's animations, T between the tone maps, P
// shows or hides the passes' times, Space pauses, L loses the device, and Escape quits.
//
// Usage: model_viewer PATH... [--model NAME] [--list] [--slots] [--visibility] [--deferred] [--pathtrace] [--samples N]
// [--estimator combined|samples|rays] [--environment FILE] [--light TERMS] [--probes MODE] [--no-sun] [--exclude
// SOURCES] [--bounces N] [--area-shadows] [--show VIEW] [--ground ALBEDO] [--ev100 VALUE] [--tone-map NAME] [--exposure
// FACTOR] [--animation N] [--time SECONDS] [--camera N] [--turn RADIANS] [--tilt RADIANS] [--zoom FACTOR]
// [--lose-device] [--capture FILE] [--linear FILE] [--capture-timeout SECONDS] [--cycle PASSES] [--skim] [--stats]
// [--passes].
//
// Each PATH is a .gltf file, whose other files are read from beside it, a .glb file, or a directory, which gives every
// model file under it. A directory that holds the variants of one model, as each of Khronos's sample assets does, gives
// one of them (viewer_list.h). The list is sorted by name. --model starts at the model called NAME, or at the model
// whose number in the list NAME is, and not at the first. --list shows the list of models, as Tab does.
//
// --slots creates a device that uses the slots alone. --visibility draws with the visibility buffer, --deferred with
// the deferred renderer and its default G-buffer, and --pathtrace with the path tracer, which adds samples to the view
// while it holds still, where the device has bindless. --samples is the samples of each pixel that a capture by the
// path tracer holds before it is written, 256 by default. --estimator has the path tracer gather the light of the
// sources that it samples and meets by its light samples alone or by its scattered rays alone, as a comparison with its
// default, which combines them (PrRenderPathtraceEstimator). The path tracer shows each model paused. --environment
// lights with an equirectangular Radiance picture (.hdr), in place of the sky and its sun. --light keeps one part of
// the light: all of it, the direct light of the lights alone, the environment alone, or the environment's diffuse light
// or its reflection alone. --probes chooses how the stage's probe volume lights the models: on, which is the default
// where the device has bindless, off, or on with a sphere drawn at each probe that shows its irradiance (spheres), its
// kind (kinds), its offset from the grid (offsets) or the residual of its last update (residuals), which the forward
// renderer draws (PrRenderForwardProbeView), or on with its rays traced through the scene in buffers on every device,
// as a device without ray queries traces them (software). --no-sun lights with the whole of an environment's image, and
// not with the sun that the renderer finds in it as a directional light beside the image's residual
// (PrStageLighting::environmentSun). --exclude leaves out the sources of the stage's light that SOURCES lists,
// separated by commas: lights, sun and environment (PrStageLighting::excluded), for every renderer, the probe volume
// and the path tracer alike, so that each source's light, with all its bounces, can be compared with the path tracer's.
// --bounces limits the path tracer's paths to N surfaces, 1 for the direct light alone. --area-shadows shadows the
// lights of an area by traced rays in the visibility buffer and the deferred renderer (pr/render_ray_shadows.h), and
// --show shows what those shadows are made from in place of the view's color: the samples, the denoised ratio, the
// motion, the disocclusion or the history. The direct light of --light has no volume, and its other parts keep it.
// --ground sets the part of the light that the stage's ground and the sky's ground reflect, from 0 to 1, and not
// kPrStageGroundAlbedo. --ev100 exposes the view at VALUE, and not as the stage meters it. --tone-map shows the view by
// the tone map that NAME names (prRenderToneMapFromName), and not by the ACES curve on luminance. --exposure scales the
// view's color by FACTOR before the tone map, and not by the factor that suits the tone map. --animation plays each
// model's animation N, from zero, and not its first. --time shows that animation at SECONDS, paused. --camera looks
// through each model's camera N, from zero. --turn, --tilt and --zoom place the orbit camera where each model starts:
// its turn about the y axis, its tilt above the model's center, and its distance as a multiple of the distance at which
// the model fills the view, which is 1. --lose-device loses the device once, when the first model has loaded, as L
// does. --capture writes a frame to FILE as a PNG once the first model has loaded, and exits. --linear also writes that
// frame's view to FILE as a portable float map (.pfm): the scene-referred linear color times the view's exposure,
// before the tone map. A capture that is not written within --capture-timeout seconds, 180 by default, prints what it
// waits for and exits with a failure.
//
// --cycle steps through the list PASSES times without a user: it waits for each model to load, draws a few frames of
// it, and goes on. After each pass it frees the last model and prints how many objects the renderer still holds, and
// how many allocations the process does. It exits with a failure if the renderer holds more after a later pass than
// after the first. With --cycle, --lose-device loses the device halfway through the first pass, as the next model
// loads, and --skim steps on every frame without waiting, as a user who holds Right down does, so that all but the last
// model of a pass are abandoned on their way.
//
// The overlay shows the frames' average times on the CPU and the GPU. --stats also prints them every second, with the
// pipelines that the renderer has made and the average GPU time of each pass of the frame's graph. --passes, or P,
// shows the most costly passes in the overlay too. Timing the passes costs the GPU some concurrency between them.

#include "pr/app.h"
#include "pr/app_select.h"
#include "pr/array.h"
#include "pr/atomic.h"
#include "pr/camera.h"
#include "pr/camera_orbit.h"
#include "pr/compress_select.h"
#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/file.h"
#include "pr/float.h"
#include "pr/float_convert.h"
#include "pr/format.h"
#include "pr/geom.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/gpu_select.h"
#include "pr/image.h"
#include "pr/image_select.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/min_max.h"
#include "pr/model.h"
#include "pr/model_select.h"
#include "pr/model_shaders.h"
#include "pr/print.h"
#include "pr/render.h"
#include "pr/render_content.h"
#include "pr/render_display.h"
#include "pr/render_environment.h"
#include "pr/render_exposure.h"
#include "pr/render_forward.h"
#include "pr/render_gbuffer.h"
#include "pr/render_mesh_content.h"
#include "pr/render_pathtrace.h"
#include "pr/render_rays.h"
#include "pr/render_resource.h"
#include "pr/render_scene.h"
#include "pr/render_visbuffer.h"
#include "pr/stage.h"
#include "pr/status.h"
#include "pr/string.h"
#include "pr/task.h"
#include "pr/texture.h"
#include "pr/texture_cache.h"
#include "pr/texture_select.h"
#include "pr/thread.h"
#include "pr/time.h"
#include "pr/type_traits.h"

#include "examples/frame_stats.h"
#include "examples/model_viewer/viewer_list.h"
#include "examples/model_viewer/viewer_overlay.h"
#include "examples/model_viewer/viewer_stage.h"

namespace {

using namespace frame_stats;
using namespace model_viewer;
using namespace pr;

// Where the orbit camera starts for each model, unless the options say: its turn about the y axis and its tilt above
// the model's center, in radians.
constexpr float kTurn = 0.25f;
constexpr float kTilt = 0.2f;

// What the window shows where it draws no model.
constexpr PrColor kEmptyColor{0.07f, 0.08f, 0.1f, 1};

// The exposure at which the ACES curve shows middle gray as middle gray. At an exposure of 1 the curve shows it a stop
// darker, as ACES's reference rendering does. The neutral tone map keeps middle gray at an exposure of 1.
constexpr float kAcesExposure = 1.45f;

// The number of frames that the window draws with the model loaded before --capture writes one, so that the swap chain
// and the renderer have warmed up.
constexpr uint32_t kCaptureFrames = 3;

// The frames that a capture with traced shadows waits past kCaptureFrames, so that the denoiser's histories hold their
// most frames.
constexpr uint32_t kShadowSettleFrames = 64;

// The tag of the timer that ends a capture that takes too long.
constexpr uint64_t kCaptureTimer = 1;

// The samples of each pixel that the path tracer adds in a frame.
constexpr uint32_t kPathtraceFrameSamples = 4;

// The most rounds of updates of the stage's probe volume after the model has loaded that the model waits for the volume
// to converge before it is settled anyway (prRenderProbeVolumeConvergence). A volume settles in a few dozen.
constexpr uint32_t kProbeTimeoutUpdates = 1200;

// The number of frames that --cycle draws of each loaded model, and the number that it draws after it has freed the
// last model of a pass, so that the renderer applies every destruction and the device frees what the frames in flight
// held.
constexpr uint32_t kCycleFrames = 3;
constexpr uint32_t kCycleSettleFrames = 30;

// The seconds that a notice stays in the overlay.
constexpr double kNoticeSeconds = 4;

// The unattended run through the list that --cycle asks for.
struct Cycle {
    uint32_t passes = 0;        // the passes to make, or zero without --cycle
    bool skims = false;         // the cycle steps on every frame, and waits only for the last model of a pass
    uint32_t pass = 0;          // the passes made
    uint32_t frames = 0;        // the frames drawn of the current model since it loaded, or since the pass's end
    uint32_t unshown = 0;       // the models of this pass that could not be shown
    bool settling = false;      // the pass's last model has been freed, and frames are letting the renderer settle
    PrRenderInfo first{};       // what the renderer held after the first pass
    bool grew = false;          // the renderer held more after a later pass
};

// The browser's window, and the device that it renders on. The light that --light keeps, to see each part of the
// shading alone.
enum {
    LightTerms_All,
    LightTerms_Direct,          // the lights alone, without the environment
    LightTerms_Environment,     // the environment alone, without the lights
    LightTerms_Diffuse,         // the environment's diffuse light alone
    LightTerms_Specular,        // the environment's reflection alone
};
typedef uint8_t LightTerms;

// Returns the stage of the window's models, whose probe volume traces with the model's shader set.
PrStageDesc stageDescOf() {
    PrStageDesc desc = prStageDescDefault();
    desc.probeShaders = prModelProbeShaders();
    return desc;
}

// How the stage's probe volume lights the models, which --probes chooses.
enum {
    ProbeMode_On,
    ProbeMode_Off,
    ProbeMode_Spheres,
    ProbeMode_Kinds,
    ProbeMode_Software,         // on, with rays traced through the scene in buffers on every device
    ProbeMode_Offsets,
    ProbeMode_Residuals,
};
typedef uint8_t ProbeMode;

struct Window {
    bool slotsOnly = false;
    LightTerms lightTerms = LightTerms_All;
    ProbeMode probes = ProbeMode_On;
    double ev100 = -1000;               // the exposure value that --ev100 gives, or below -100 for the stage's
    PrStageDesc stageDesc = stageDescOf();
    PrRenderScene noLights{};        // a scene without lights, for --light, while the renderer lives
    bool drawsVisbuffer = false;     // the view is drawn by the visibility buffer where the device has one
    bool drawsGbuffer = false;       // the view is drawn by the deferred renderer where the device has one
    bool drawsPathtrace = false;     // the view is drawn by the path tracer where the device has one
    bool noSun = false;              // an environment's sun is not a light of its own
    PrStageSourceFlags excluded = 0; // the sources of the stage's light that --exclude leaves out
    uint32_t maxBounces = 0;         // the most surfaces that a path tracer's path scatters off, or 0 for its default
    bool areaShadows = false;        // the lights of an area are shadowed by traced rays
    uint8_t show = 0;                // what the view shows of its traced shadows, as the renderers' Show enums count
    uint32_t captureSamples = 256;   // the samples of each pixel of a capture by the path tracer
    PrRenderPathtraceEstimator estimator = PrRenderPathtraceEstimator_Combined;
    PrRenderToneMap toneMap = PrRenderToneMap_AcesLuminance;
    double exposure = 0;        // the factor that --exposure gives, or 0 for the factor that suits the tone map
    PrStringView capturePath{};
    PrStringView linearPath{};          // where --linear writes the captured frame's view, or empty
    double captureTimeout = 180;        // the seconds after which a capture fails
    PrStringView environmentPath{};     // the picture that --environment names, or empty for the sky
    bool losesDevice = false;           // the window has yet to lose its device, as --lose-device asks
    uint32_t animation = 0;             // the animation that each model plays, if it has it
    uint32_t modelCamera = UINT32_MAX;  // the camera of its own that each model is seen through, if it has it
    double seconds = -1;                // the time that each model's animation is paused at, or negative to play it
    Cycle cycle;

    // The list, and the entry that the user chose. `shown` is the stage that the frame draws, or null before the first
    // has loaded. `next` is the stage of the current entry while it is on its way, and null once it is shown. The
    // stages last through a lost device, and their scenes are made again in the new renderer.
    Array<ModelEntry> models;
    uint32_t current = 0;
    Loader loader;
    Stage* shown = nullptr;
    Stage* next = nullptr;
    double chosenAt = 0;                // when the user chose the current entry, in seconds
    bool paused = false;
    bool listsModels = false;
    String notice;                      // a sentence that the overlay shows until `noticeUntil`
    double noticeUntil = 0;

    // The camera: the orbit camera, which is at a place on a sphere about the model, or one of the model's own. The
    // orbit fits the stage's sphere each time its revision changes, and takes the input that the events gather.
    uint32_t camera = 0;        // 0 for the orbit camera, or 1 more than the index of one of the model's cameras
    PrCameraOrbit orbit = prCameraOrbitDefault();
    uint64_t fitted = 0;        // the stage's revision that the orbit last fitted, or zero for none
    PrCameraInput input{};
    float firstTurn = kTurn;    // where the orbit camera starts for each model
    float firstTilt = kTilt;
    float firstZoom = 1;        // the distance, as a multiple of the distance at which the sphere fills the view
    bool dragging = false;

    PrApp* app = nullptr;
    PrAppWindow* window = nullptr;
    PrCompressCodecSet* compress = nullptr;
    PrGpuDevice* device = nullptr;
    PrGpuSwapChain* swapChain = nullptr;

    // The textures of the device, which the renderer realizes the models' images in. It lasts through a lost device,
    // and moves to the next one.
    PrTextureCache* PR_NULLABLE textures = nullptr;
    PrRender* render = nullptr;
    PrRenderForward* forward = nullptr;
    PrRenderVisbuffer* PR_NULLABLE visbuffer = nullptr;
    PrRenderGbuffer* PR_NULLABLE gbuffer = nullptr;
    PrRenderPathtrace* PR_NULLABLE pathtrace = nullptr;
    PrRenderView* PR_NULLABLE view = nullptr;       // what outlives a frame for the window's view
    uint32_t tracedSamples = 0;                     // the samples of each pixel that the path tracer's view holds
    PrGpuGraph* graph = nullptr;                    // the frame's passes, built again each frame

    // The picture that lights every stage in place of the sky, which --environment names, or null.
    const PrTextureSource* PR_NULLABLE environment = nullptr;

    Overlay overlay;
    PrDrawRenderer* drawRenderer = nullptr;
    PrDrawFrame* drawFrame = nullptr;

    uint32_t settledFrames = 0; // the frames drawn with the current model shown and loaded, and its probes settled

    // The updates of the stage's probe volume when the current model had loaded, or UINT32_MAX before.
    uint32_t loadedProbeUpdates = UINT32_MAX;

    bool probeTimedOut = false; // the wait for the probes' convergence timed out, and said so
    uint8_t probeState = 0;     // the volume's settling and convergence that --stats last reported, as bits
    float viewExposure = 1;     // the exposure of the last frame's view, which --stats reports
    float reportedSun = 0;      // the sine of the radius of the environment's sun that --stats last reported
    bool captureRequested = false;
    bool linearRequested = false; // the captured frame reads the view's color back for --linear
    bool captureFailed = false;   // the capture timed out
    bool printsStats = false;
    bool showsPasses = false;   // the overlay shows the most costly passes on the GPU, as --passes and P ask
    FrameStats frameStats;      // what the overlay shows and --stats prints
    Atomic<bool> captured;      // set on the device's thread once the capture is written
    Atomic<bool> linearWritten; // set on the device's thread once --linear's file is written
};

double now() {
    return prTimeMonotonicMilliseconds() / 1000;
}

// ---------------------------------------------------------------------------------------------------------------------
// The models

// Makes the entry at `index` the current one, and starts loading it, unless it is the model shown. The model that was
// on its way is abandoned.
void choose(Window& w, uint32_t index) {
    w.current = index;
    w.settledFrames = 0;
    w.loadedProbeUpdates = UINT32_MAX;
    w.probeTimedOut = false;
    stageDestroy(w.next);
    w.next = nullptr;
    PrStringView path = w.models[index].path;
    if (w.shown != nullptr && w.shown->path == path)
        return;
    w.next = stageCreate(w.loader, path, w.animation);
    w.chosenAt = now();
}

// Chooses the entry `delta` after the current one, or the end of the list that lies before it.
void step(Window& w, int64_t delta) {
    int64_t last = int64_t(w.models.count()) - 1;
    int64_t index = clamp(int64_t(w.current) + delta, int64_t(0), last);
    if (uint32_t(index) != w.current)
        choose(w, uint32_t(index));
}

// Shows the model that is on its way, once it is worth showing in place of the one before it. The stage enters the
// renderer as soon as its file is read, and its model loads while the frames draw the stage that is shown. The camera
// and the animation start again for the new model.
void showNext(Window& w);

// Puts a stage in the window's renderer, with its probe volume turned off if --probes says so, or if the path tracer
// draws the view, which reads no volume.
void enterStage(Window& w, Stage& stage) {
    stageEnter(stage, w.render, w.environment, w.stageDesc);
    if (stage.presentation == nullptr)
        return;
    PrStageLighting lighting = prStageLighting(stage.presentation);
    if (w.probes == ProbeMode_Off || w.drawsPathtrace)
        lighting.probes = false;
    lighting.environmentSun = !w.noSun;
    lighting.excluded = w.excluded;
    prStageSetLighting(stage.presentation, &lighting);
}

void showNext(Window& w) {
    if (w.next == nullptr || !w.next->isRead.load())
        return;
    if (!stageIsDrawn(*w.next))
        enterStage(w, *w.next);
    if (!stageHasShape(*w.next))
        return;
    stageDestroy(w.shown);
    w.shown = w.next;
    w.next = nullptr;
    // The view's histories belong to the model before.
    if (w.view != nullptr)
        prRenderViewReset(w.view);
    w.settledFrames = 0;
    w.loadedProbeUpdates = UINT32_MAX;
    w.probeTimedOut = false;
    w.camera = 0;
    w.orbit = prCameraOrbitDefault();
    w.orbit.yaw = w.firstTurn;
    w.orbit.pitch = w.firstTilt;
    w.fitted = 0;
    w.paused = false;
    if (w.shown->model == nullptr)
        return;
    if (w.modelCamera < prModelCameraCount(w.shown->model))
        w.camera = w.modelCamera + 1;
    if (w.seconds >= 0) {
        prModelPlacementSetTime(w.shown->placement, float(w.seconds));
        w.paused = true;
    }
    // A model that plays writes its scene each frame, which begins the path tracer's samples again, so the path tracer
    // shows it paused until Space plays it.
    if (w.drawsPathtrace)
        w.paused = true;
}

// Returns true if the frame draws the current model and nothing of it is loading.
bool isSettled(Window& w) {
    if (w.next != nullptr || w.shown == nullptr || !stageIsLoaded(*w.shown))
        return false;
    // A model that cannot be shown has no stage of lights, and nothing to wait for.
    if (w.shown->presentation == nullptr)
        return true;
    // The stage's probe volume has converged by a measure taken since the model loaded, or the wait timed out.
    PrStageProbeInfo probes = prStageProbeInfo(w.shown->presentation);
    if (!probes.active)
        return true;
    if (w.loadedProbeUpdates == UINT32_MAX)
        w.loadedProbeUpdates = probes.volume.updates;
    if (probes.convergence.converged && probes.convergence.updates > w.loadedProbeUpdates)
        return true;
    if (probes.volume.updates - w.loadedProbeUpdates < kProbeTimeoutUpdates)
        return false;
    if (!w.probeTimedOut) {
        w.probeTimedOut = true;
        printError("model_viewer: the probe volume did not converge in {} updates (residual {})\n",
            kProbeTimeoutUpdates, probes.convergence.residual);
    }
    return true;
}

// Prints the convergence of the stage's probe volume whenever the volume begins or ends settling, or converges, for
// --stats.
void reportProbes(Window& w) {
    if (w.shown == nullptr || w.shown->presentation == nullptr)
        return;
    PrStageProbeInfo probes = prStageProbeInfo(w.shown->presentation);
    if (!probes.active)
        return;
    uint8_t state = uint8_t((probes.convergence.settling ? 1 : 0) | (probes.convergence.converged ? 2 : 0));
    if (state == w.probeState)
        return;
    w.probeState = state;
    print("model_viewer: probes after {} updates: {}{}, residual {:.4f}, spread {:.4f}, {} awake, {} placing, exposure {}\n",
        probes.volume.updates, probes.convergence.settling ? "settling" : "settled",
        probes.convergence.converged ? ", converged" : "", probes.convergence.residual, probes.convergence.spread,
        probes.convergence.awake, probes.convergence.placing, w.viewExposure);
}

// Returns the window's camera for a target of `extent`.
PrCamera cameraOf(Window& w, PrUVec2 extent) {
    const Stage& stage = *w.shown;
    float aspect = float(extent.x) / float(extent.y);
    if (w.camera != 0)
        return prModelPlacementCamera(stage.placement, w.camera - 1, aspect);
    return prCameraOrbitCamera(&w.orbit, aspect);
}

// Moves the animation of the model shown by `delta` seconds, and writes its pose to the scene. Called before the
// renderer's frame begins, which is when the pose takes effect.
void updateModel(Window& w, float delta) {
    if (!w.paused)
        prModelPlacementAdvance(w.shown->placement, delta);
    prModelUpdate(w.shown->model);
    prStageUpdate(w.shown->presentation, delta);
    // The orbit frames the stage again each time its sphere changes, at the zoom that the options give.
    PrSphere sphere{};
    uint64_t revision = prStageRevision(w.shown->presentation);
    if (revision != w.fitted && prStageSphere(w.shown->presentation, &sphere)) {
        prCameraOrbitFit(&w.orbit, sphere);
        w.orbit.distance = w.orbit.shownDistance = w.orbit.fitDistance * w.firstZoom;
        w.fitted = revision;
    }
    prCameraOrbitAdvance(&w.orbit, &w.input, delta);
    w.input = PrCameraInput{};
}

// Adds the passes that draw the scene of the model shown to the frame's graph. Returns the texture that will hold the
// view's color. The stage gives what lights the scene and the view's exposure.
PrGpuGraphTexture addView(Window& w, PrUVec2 extent) {
    PrCamera camera = cameraOf(w, extent);
    PrRenderViewFrameDesc viewDesc = prRenderViewFrameDescDefault();
    viewDesc.camera = camera;
    viewDesc.extent = extent;
    const PrRenderViewFrame* viewFrame = prRenderViewFrame(w.view, w.graph, &viewDesc);
    // The scene's content in the frame, and what lights it.
    PrRenderContentFrame* content = prRenderContentPrepare(w.shown->content, w.graph, nullptr, 0);
    PrStageFrame lit{};
    prStageFrame(w.shown->presentation, w.graph, content, &lit);
    float exposure = w.ev100 > -100 ? prRenderExposureFromEv100(float(w.ev100)) : lit.exposure;
    w.viewExposure = exposure;
    // The sun of the environment that lights the frame, which the residual's background draws as a disc.
    if (w.printsStats && lit.environment.sunSine != w.reportedSun) {
        w.reportedSun = lit.environment.sunSine;
        float sine = lit.environment.sunSine;
        PrVec3 d = lit.environment.sunDirection;
        PrVec3 irradiance = lit.environment.sunRadiance * (3.14159265f * sine * sine);
        print("model_viewer: environment's sun toward ({:.4f}, {:.4f}, {:.4f}), radius {:.4f} rad, irradiance ({:.1f}, "
            "{:.1f}, {:.1f})\n", d.x, d.y, d.z, sine, irradiance.x, irradiance.y, irradiance.z);
    }
    // The path tracer samples the whole environment, and lights with no sun of the environment's beside it.
    if (w.pathtrace != nullptr) {
        lit.lights = lit.tracedLights;
        lit.environment = lit.tracedEnvironment;
    }
    if (w.lightTerms != LightTerms_All && w.noLights.id == 0)
        w.noLights = prRenderSceneCreate(w.render);
    PrRenderFrameEnvironment black = prRenderFrameEnvironmentBlack(w.render);
    switch (w.lightTerms) {
        case LightTerms_All:
            break;
        case LightTerms_Direct:
            lit.environment = black;
            lit.probes = nullptr;
            break;
        case LightTerms_Environment:
            lit.lights = w.noLights;
            break;
        case LightTerms_Diffuse:
            lit.lights = w.noLights;
            lit.environment.cube = black.cube;
            lit.environment.sampler = black.sampler;
            lit.environment.levels = black.levels;
            break;
        case LightTerms_Specular:
            lit.lights = w.noLights;
            for (PrVec3& coefficient : lit.environment.irradiance)
                coefficient = PrVec3{0, 0, 0};
            break;
    }
    if (w.pathtrace != nullptr) {
        PrRenderPathtraceViewDesc view = prRenderPathtraceViewDescDefault();
        view.frame = viewFrame;
        view.exposure = exposure;
        view.samples = kPathtraceFrameSamples;
        if (w.capturePath.size != 0)
            view.sampleLimit = w.captureSamples;
        PrRenderPathtraceDesc desc = prRenderPathtraceDescDefault();
        desc.rays = lit.rays;
        desc.lights = lit.lights;
        desc.environment = lit.environment;
        desc.time = lit.time;
        desc.estimator = w.estimator;
        if (w.maxBounces != 0)
            desc.maxBounces = w.maxBounces;
        desc.views = &view;
        desc.viewCount = 1;
        PrRenderPathtraceViewResult result{};
        prRenderPathtraceAdd(w.pathtrace, w.graph, &desc, &result);
        w.tracedSamples = result.samples;
        return result.color;
    }
    if (w.gbuffer != nullptr) {
        PrRenderGbufferViewDesc view = prRenderGbufferViewDescDefault();
        view.camera = camera;
        view.extent = extent;
        view.exposure = exposure;
        view.frame = viewFrame;
        view.areaShadows = w.areaShadows;
        if (w.show != 0)
            view.show = PrRenderGbufferShow(PrRenderGbufferShow_ShadowSamples + w.show - 1);
        PrRenderGbufferDesc desc = prRenderGbufferDescDefault();
        desc.rays = lit.rays;
        desc.contents = &content;
        desc.contentCount = 1;
        desc.lights = lit.lights;
        desc.environment = lit.environment;
        desc.time = lit.time;
        desc.probes = lit.probes;
        desc.views = &view;
        desc.viewCount = 1;
        PrRenderGbufferViewTextures textures{};
        prRenderGbufferAdd(w.gbuffer, w.graph, &desc, &textures);
        return textures.color;
    }
    if (w.visbuffer != nullptr) {
        PrRenderVisbufferViewDesc view = prRenderVisbufferViewDescDefault();
        view.camera = camera;
        view.extent = extent;
        view.exposure = exposure;
        view.frame = viewFrame;
        view.areaShadows = w.areaShadows;
        view.show = PrRenderVisbufferShow(w.show);
        PrRenderVisbufferDesc desc = prRenderVisbufferDescDefault();
        desc.rays = lit.rays;
        desc.contents = &content;
        desc.contentCount = 1;
        desc.lights = lit.lights;
        desc.environment = lit.environment;
        desc.time = lit.time;
        desc.probes = lit.probes;
        desc.views = &view;
        desc.viewCount = 1;
        PrRenderVisbufferViewTextures textures{};
        prRenderVisbufferAdd(w.visbuffer, w.graph, &desc, &textures);
        return textures.color;
    }
    PrRenderForwardViewDesc view = prRenderForwardViewDescDefault();
    view.camera = camera;
    view.extent = extent;
    view.exposure = exposure;
    if (w.probes == ProbeMode_Spheres)
        view.probeView = PrRenderForwardProbeView_Irradiance;
    else if (w.probes == ProbeMode_Kinds)
        view.probeView = PrRenderForwardProbeView_Kinds;
    else if (w.probes == ProbeMode_Offsets)
        view.probeView = PrRenderForwardProbeView_Offsets;
    else if (w.probes == ProbeMode_Residuals)
        view.probeView = PrRenderForwardProbeView_Residuals;
    PrRenderForwardDesc desc = prRenderForwardDescDefault();
    desc.contents = &content;
    desc.contentCount = 1;
    desc.lights = lit.lights;
    desc.environment = lit.environment;
    desc.time = lit.time;
    desc.probes = lit.probes;
    desc.views = &view;
    desc.viewCount = 1;
    PrRenderForwardViewTextures textures{};
    prRenderForwardAdd(w.forward, w.graph, &desc, &textures);
    return textures.color;
}

// Returns the pipelines that the window's frame renderers have made.
FramePipelines pipelinesOf(const Window& w) {
    PrRenderForwardPipelineInfo forward = prRenderForwardPipelineInfo(w.forward);
    FramePipelines pipelines{forward.count, forward.seconds};
    if (w.visbuffer != nullptr) {
        PrRenderVisbufferPipelineInfo visbuffer = prRenderVisbufferPipelineInfo(w.visbuffer);
        pipelines.count += visbuffer.count;
        pipelines.seconds += visbuffer.seconds;
    }
    if (w.gbuffer != nullptr) {
        PrRenderGbufferPipelineInfo gbuffer = prRenderGbufferPipelineInfo(w.gbuffer);
        pipelines.count += gbuffer.count;
        pipelines.seconds += gbuffer.seconds;
    }
    return pipelines;
}

// Shows `text` in the overlay for a few seconds.
void notify(Window& w, PrStringView text) {
    w.notice = text;
    w.noticeUntil = now() + kNoticeSeconds;
}

// Adds the files and the directories that were dropped on the window to the list, and chooses the first model among
// them.
void addDropped(void* PR_NULLABLE context, PrStatus status, const PrAppDataFile* PR_NULLABLE files, uint32_t count) {
    Window& w = *static_cast<Window*>(context);
    if (status != PrStatus_Ok)
        count = 0;
    // An entry's index changes as the list takes others before it, so the entries are followed by their paths.
    String current = w.models[w.current].path;
    String first;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t index = modelListAdd(w.models, files[i].path);
        if (index != kModelNone && first.isEmpty())
            first = w.models[index].path;
    }
    w.current = modelListFindPath(w.models, current);
    if (first.isEmpty()) {
        notify(w, "Nothing that was dropped is a glTF or USD file, or a directory that holds one");
        return;
    }
    uint32_t chosen = modelListFindPath(w.models, first);
    if (chosen != w.current)
        choose(w, chosen);
}

// ---------------------------------------------------------------------------------------------------------------------
// The device and the frame

// Add a pass or work to a graph, whose callback is `draw` or `record`: a function object that the graph's memory holds
// for the frame. What it captures is copied as bytes, and must outlive the graph's recording.
template <typename Draw>
PrGpuGraphPass graphAddPass(PrGpuGraph* graph, const PrGpuGraphPassDesc& desc, const Draw& draw) {
    static_assert(isTriviallyCopyable<Draw> && alignof(Draw) <= 16);
    void* context = prGpuGraphAlloc(graph, sizeof(Draw));
    prMemCopy(context, &draw, sizeof(Draw));
    return prGpuGraphAddPass(graph, &desc, [](void* PR_NULLABLE held, PrGpuPass* pass) {
        (*static_cast<const Draw*>(held))(pass);
    }, context);
}
template <typename Record>
PrGpuGraphPass graphAddWork(PrGpuGraph* graph, PrStringView name, const Record& record) {
    static_assert(isTriviallyCopyable<Record> && alignof(Record) <= 16);
    void* context = prGpuGraphAlloc(graph, sizeof(Record));
    prMemCopy(context, &record, sizeof(Record));
    return prGpuGraphAddWork(graph, name, [](void* PR_NULLABLE held, PrGpuCommands* commands) {
        (*static_cast<const Record*>(held))(commands);
    }, context);
}

// Opens the equirectangular picture at `path` that lights every stage in place of the sky. Returns false, with a
// message, if the file is not a picture that the texture formats open.
bool openEnvironment(Window& w, PrStringView path) {
    // A file's reads complete during the call, so the open does too.
    struct Opened {
        PrStatus status = PrStatus_NotSupported;
        const PrTextureSource* source = nullptr;
    } opened;
    PrBlobSource* bytes = prBlobSourceCreateFile(path);
    prTextureFormatSetOpen(w.loader.textures, bytes, path, nullptr,
        [](void* PR_NULLABLE context, PrStatus status, const PrTextureSource* PR_NULLABLE source) {
            Opened& o = *static_cast<Opened*>(context);
            o.status = status;
            o.source = source;
        }, &opened);
    prBlobSourceRelease(bytes);
    PrStatus status = opened.status;
    w.environment = opened.source;
    if (status != PrStatus_Ok)
        printError("model_viewer: {} is not a picture that the viewer can light with ({})\n", path,
            prStatusName(status));
    return status == PrStatus_Ok;
}

// Frees what the window made on its device, and the device. The stages leave the renderer first, once the loader has
// freed the stages that were in it, and keep everything that is not on the device.
void closeDevice(Window& w) {
    loaderWait(w.loader);
    if (w.shown != nullptr)
        stageLeave(*w.shown);
    if (w.next != nullptr)
        stageLeave(*w.next);
    prDrawFrameDestroy(w.drawFrame);
    prDrawRendererDestroy(w.drawRenderer);
    prRenderViewDestroy(w.view);
    prRenderPathtraceDestroy(w.pathtrace);
    prRenderGbufferDestroy(w.gbuffer);
    prRenderVisbufferDestroy(w.visbuffer);
    prRenderForwardDestroy(w.forward);
    prRenderDestroy(w.render);
    prGpuGraphDestroy(w.graph);
    prGpuSwapChainDestroy(w.swapChain);
    // The cache frees its textures on the device before the device goes, and moves to the next device.
    if (w.textures != nullptr)
        prTextureCacheSetDevice(w.textures, w.device);
    prGpuDeviceDestroy(w.device);
    w.drawFrame = nullptr;
    w.drawRenderer = nullptr;
    w.render = nullptr;
    w.forward = nullptr;
    w.visbuffer = nullptr;
    w.gbuffer = nullptr;
    w.pathtrace = nullptr;
    w.view = nullptr;
    w.tracedSamples = 0;
    w.graph = nullptr;
    w.swapChain = nullptr;
    w.device = nullptr;
    w.settledFrames = 0;
    w.loadedProbeUpdates = UINT32_MAX;
    w.probeTimedOut = false;
}

// Creates the device on the pool, if the window has none.
void requestDevice(Window& w) {
    if (w.device != nullptr)
        return;
    PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
    options.pool = w.loader.pool;
    options.slotsOnly = w.slotsOnly;
    w.device = prGpuDeviceCreate(PrGpuBackend_Default, &options);
}

// Returns true if the window can render. Frees a lost device, which includes one whose creation failed, with everything
// made on it, and creates another. Makes the swap chain and the renderers once the device is ready, and puts the stage
// that is shown in the new renderer.
bool openDevice(Window& w) {
    if (w.device != nullptr && prGpuDeviceIsLost(w.device)) {
        if (w.swapChain == nullptr)
            printError("model_viewer: no GPU device ({})\n", prStatusName(prGpuDeviceLostStatus(w.device)));
        closeDevice(w);
    }
    requestDevice(w);
    if (w.device == nullptr || !prGpuDeviceIsReady(w.device) || prGpuDeviceIsLost(w.device))
        return false;
    if (w.swapChain != nullptr)
        return true;
    PrSurface surface{};
    PrGpuSwapChainDesc desc{.intent = PrGpuSwapChainIntent_Sdr};
    bool opened = prAppWindowSurface(w.window, &surface) == PrStatus_Ok &&
        prGpuSwapChainCreate(w.device, &surface, &desc, &w.swapChain) == PrStatus_Ok &&
        prDrawRendererCreate(PrDrawRendererBackend_Default, w.device, nullptr, &w.drawRenderer) == PrStatus_Ok;
    if (opened && w.textures == nullptr) {
        PrTextureCacheDesc cache = prTextureCacheDescDefault(w.device);
        cache.tasks = w.loader.pool;
        w.textures = prTextureCacheCreate(&cache);
    } else if (opened) {
        prTextureCacheSetDevice(w.textures, w.device);
    }
    if (opened) {
        PrRenderOptions options = prRenderOptionsDefault();
        options.textures = w.textures;
        options.tasks = w.loader.pool;
        options.shaders = prModelShaderSet();
        // The stage's probe volume, the path tracer and traced shadows trace the meshes, which the renderer keeps for
        // rays.
        if (w.probes != ProbeMode_Off || w.drawsPathtrace || w.areaShadows)
            options.rayTracing = PrRenderRayTracing_Auto;
        if (w.probes == ProbeMode_Software)
            options.rayTracing = PrRenderRayTracing_Software;
        opened = prRenderCreate(w.device, &options, &w.render) == PrStatus_Ok &&
            prRenderForwardCreate(w.render, prModelForwardShaders(), &w.forward) == PrStatus_Ok;
    }
    // A device without bindless has no visibility buffer and no deferred renderer, and the forward renderer draws the
    // view instead.
    if (opened && w.drawsVisbuffer)
        prRenderVisbufferCreate(w.render, prModelVisbufferShaders(), &w.visbuffer);
    if (opened && w.drawsGbuffer)
        prRenderGbufferCreate(w.render, prModelGbufferShaders(), &w.gbuffer);
    if (opened && w.drawsPathtrace)
        prRenderPathtraceCreate(w.render, prModelPathtraceShaders(), &w.pathtrace);
    if (opened)
        w.view = prRenderViewCreate(w.render);
    if (!opened) {
        printError("model_viewer: the device cannot render to the window\n");
        closeDevice(w);
        // A device that cannot render is not created again, so that the failure is reported once.
        prAppStop(w.app);
        return false;
    }
    w.drawFrame = prDrawFrameCreate(w.drawRenderer);
    w.graph = prGpuGraphCreate(w.device, nullptr);
    if (w.shown != nullptr)
        enterStage(w, *w.shown);
    PrGpuDeviceInfo info = prGpuDeviceInfo(w.device);
    PrStringView binding = (info.features & PrGpuFeatureFlag_Bindless) != 0 ? "handles" : "slots";
    print("model_viewer: rendering on {} ({}), with {}\n", info.backend, info.adapter, binding);
    return true;
}

// Writes the texels of the frame that the swap chain captured, which are BGRA, to the capture's file as a PNG. Called
// on the device's thread once the frame's work is done.
void writeCapture(void* PR_NULLABLE context, PrPixelView texels, PrGpuFormat format) {
    Window& w = *static_cast<Window*>(context);
    Array<uint8_t> rgba(size_t(texels.extent.x) * texels.extent.y * 4);
    PrPixelView pixels{rgba.begin(), size_t(texels.extent.x) * 4, texels.extent};
    bool converted = prGpuCaptureToRgba8(texels, format, PrPixels{rgba.begin(), pixels.stride, pixels.extent});
    size_t size = 0;
    prImageCodecSetEncode(w.loader.images, "image/png", pixels, nullptr, 0, &size);
    Array<uint8_t> png(size);
    bool written = converted &&
        prImageCodecSetEncode(w.loader.images, "image/png", pixels, png.begin(), size, &size) == PrStatus_Ok &&
        prFileWrite(w.capturePath, PrByteView{png.begin(), size});
    if (!written)
        printError("model_viewer: could not write {}\n", w.capturePath);
    w.captured.store(true);
}

// Writes the view's color of the captured frame, which is four half floats a texel, to --linear's file as a portable
// float map: scene-referred linear sRGB times the view's exposure, before the tone map, with its rows from the bottom.
// Called on the device's thread once the frame's work is done.
void writeLinear(void* PR_NULLABLE context, PrPixelView texels) {
    Window& w = *static_cast<Window*>(context);
    String text = format("PF\n{} {}\n-1.0\n", texels.extent.x, texels.extent.y);
    PrStringView header = text.view();
    Array<uint8_t> bytes(header.size + size_t(texels.extent.x) * texels.extent.y * 12);
    prMemCopy(bytes.begin(), header.data, header.size);
    uint8_t* out = bytes.begin() + header.size;
    for (uint32_t y = texels.extent.y; y-- > 0;) {
        const uint8_t* row = texels.data + size_t(y) * texels.stride;
        for (uint32_t x = 0; x < texels.extent.x; ++x) {
            for (uint32_t c = 0; c < 3; ++c) {
                PrFloat16 half;
                prMemCopy(&half, row + (x * 4 + c) * 2, 2);
                float value = prFloat16ToFloat(half);
                prMemCopy(out, &value, 4);
                out += 4;
            }
        }
    }
    if (!prFileWrite(w.linearPath, PrByteView{bytes.begin(), bytes.count()}))
        printError("model_viewer: could not write {}\n", w.linearPath);
    w.linearWritten.store(true);
}

// Renders a frame into the swap chain's texture at `extent` target pixels and presents it.
void render(Window& w, PrUVec2 extent, float delta) {
    PrTimePerf began = prTimePerfNow();
    PrGpuSwapChainFrame frame{};
    PrGpuCommands* commands = nullptr;
    // The frame that the capture takes draws into the swap chain's own texture, and is not presented. A capture by the
    // path tracer waits for the view to hold its samples.
    bool due = w.settledFrames == kCaptureFrames + (w.areaShadows ? kShadowSettleFrames : 0);
    if (w.pathtrace != nullptr) {
        due = w.settledFrames >= kCaptureFrames && !w.captureRequested && w.tracedSamples >= w.captureSamples;
    }
    if (w.capturePath.size != 0 && due) {
        prGpuSwapChainRequestCapture(w.swapChain, writeCapture, &w);
        w.captureRequested = true;
    }
    if (prGpuSwapChainAcquire(w.swapChain, extent, &frame) != PrStatus_Ok ||
            !prGpuCommandsBegin(w.device, nullptr, &commands))
        return;
    PrGpuTexture drawable = frame.color;
    PrPixelFormat format{};
    prGpuFormatToPixelFormat(prGpuSwapChainInfo(w.swapChain).format, &format);

    // The window draws a scene unless no model has loaded yet, or the one that it shows has none.
    bool drawsScene = w.shown != nullptr && stageIsDrawn(*w.shown);
    prGpuGraphBegin(w.graph);
    // The passes are timed only while their times are shown or printed, since a timed pass shares no encoder.
    bool timesPasses = w.showsPasses || w.printsStats;
    prGpuGraphSetTiming(w.graph, timesPasses ? PrGpuGraphTiming_Passes : PrGpuGraphTiming_Off);
    if (timesPasses)
        frameStatsPasses(w.frameStats, w.graph);
    if (drawsScene)
        updateModel(w, delta);
    prRenderFrameBegin(w.render);
    PrGpuGraphTexture sceneColor{};
    if (drawsScene)
        sceneColor = addView(w, extent);
    if (drawsScene && w.captureRequested && !w.linearRequested && w.linearPath.size != 0) {
        w.linearRequested = true;
        PrGpuGraph* graph = w.graph;
        Window* window = &w;
        PrGpuGraphPass read = graphAddWork(w.graph, "read linear", [graph, sceneColor, window](PrGpuCommands* commands) {
            PrGpuTexture texture = prGpuGraphTexture(graph, sceneColor);
            prGpuCommandsReadTexture(commands, texture, PrGpuAccessFlag_ShaderRead, writeLinear, window);
        });
        prGpuGraphUseTexture(w.graph, read, sceneColor, PrGpuAccessFlag_ShaderRead);
    }
    // The 2D prepares its own textures before the pass that it draws in begins.
    graphAddWork(w.graph, "prepare 2D", [&w, extent, format](PrGpuCommands* recording) {
        PrDrawTarget target{.extent = extent, .format = format, .commands = recording};
        prDrawFramePrepare(w.drawFrame, w.overlay.list, &target);
    });
    PrGpuGraphTexture target = prGpuGraphImportTexture(w.graph, drawable, PrGpuAccessFlag_Discard);
    prGpuGraphLeaveTexture(w.graph, target, PrGpuAccessFlag_Present);
    PrGpuGraphPassDesc desc{
        .name = "display",
        .viewCount = 1,
        .colorCount = 1,
        .color = {{.texture = target, .load = PrGpuLoad_Clear, .store = PrGpuStore_Keep}},
        .clearColor = {kEmptyColor},
    };
    // The view's color is drawn tone mapped, and the overlay over it, in one pass.
    PrGpuGraphPass display = graphAddPass(w.graph, desc, [&w, sceneColor, drawsScene](PrGpuPass* pass) {
        PrRenderDisplayOptions shownAs = prRenderDisplayOptionsDefault();
        shownAs.toneMap = w.toneMap;
        shownAs.exposure = w.toneMap == PrRenderToneMap_Neutral ? 1 : kAcesExposure;
        if (w.exposure > 0)
            shownAs.exposure = float(w.exposure);
        if (drawsScene)
            prRenderDisplayDraw(w.render, pass, prGpuGraphTexture(w.graph, sceneColor), &shownAs);
        prDrawFrameRender(w.drawFrame, pass, PrIVec2{0, 0});
    });
    if (drawsScene)
        prGpuGraphUseTexture(w.graph, display, sceneColor, PrGpuAccessFlag_FragmentRead);
    prGpuGraphRecord(w.graph, commands);
    prGpuSwapChainPresent(w.swapChain, commands);
    frameStatsSubmit(w.frameStats, commands, prTimePerfMilliseconds(began, prTimePerfNow()));
    prGpuCommandsSubmit(commands);
    if (isSettled(w))
        ++w.settledFrames;
    if (w.losesDevice && w.cycle.passes == 0 && w.settledFrames != 0) {
        // The next frame finds the device lost, and the model loads again on a new one before a capture.
        w.losesDevice = false;
        w.settledFrames = 0;
        w.loadedProbeUpdates = UINT32_MAX;
        w.probeTimedOut = false;
        prGpuDeviceSimulateLoss(w.device);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// The unattended run

// Ends a pass of the cycle once the frames after it have let the renderer settle: prints what the renderer and the
// process still hold, and begins the next pass, or stops the application after the last.
void endPass(Window& w) {
    Cycle& c = w.cycle;
    if (w.loader.jobs.load() != 0) {
        c.frames = 0;
        return;
    }
    if (++c.frames == kCycleSettleFrames) {
        // The device frees what the frames before this one held, and the allocator gives back what it has free, so that
        // the process's memory is what the viewer holds at rest.
        prGpuDeviceWaitIdle(w.device);
        prMemoryTrim();
        PrRenderInfo info = prRenderInfo(w.render);
        print("model_viewer: pass {} of {}: {} models, {} not shown; the renderer holds {} meshes, {} textures, {} "
            "materials, {} environments and {} scenes, and the process {} allocations\n", c.pass + 1, c.passes,
            w.models.count(), c.unshown, info.meshCount, info.textureCount, info.materialCount, info.environmentCount,
            info.sceneCount, prMemoryLiveCount());
        if (c.pass == 0)
            c.first = info;
        c.grew = c.grew || info.meshCount > c.first.meshCount || info.textureCount > c.first.textureCount ||
            info.materialCount > c.first.materialCount || info.environmentCount > c.first.environmentCount ||
            info.sceneCount > c.first.sceneCount;
    }
    // The frames after the line give a tool that watches the process time to read its memory at rest.
    if (c.frames < 2 * kCycleSettleFrames)
        return;
    c.settling = false;
    c.frames = 0;
    c.unshown = 0;
    if (++c.pass == c.passes) {
        if (c.grew)
            printError("model_viewer: the renderer holds more than it did after the first pass\n");
        prAppStop(w.app);
        return;
    }
    choose(w, 0);
}

// Moves the cycle on by one frame: goes to the next model once the current one has loaded and been drawn, and frees the
// last model of a pass.
void cycle(Window& w) {
    Cycle& c = w.cycle;
    if (c.settling) {
        endPass(w);
        return;
    }
    if (c.skims && w.current + 1 < w.models.count()) {
        choose(w, w.current + 1);
        return;
    }
    if (!isSettled(w) || ++c.frames < kCycleFrames)
        return;
    c.frames = 0;
    const Stage& stage = *w.shown;
    PrStringView name = w.models[w.current].name;
    if (stage.model == nullptr) {
        ++c.unshown;
        if (c.pass == 0)
            print("model_viewer: {} cannot be shown: {}\n", name, stage.reason);
    } else if (c.pass == 0) {
        PrModelProgress progress = prModelProgress(stage.model);
        if (progress.meshesFailed + progress.imagesFailed != 0)
            print("model_viewer: {}: {} meshes and {} images failed to load\n", name, progress.meshesFailed,
                progress.imagesFailed);
    }
    if (w.current + 1 < w.models.count()) {
        choose(w, w.current + 1);
        if (w.losesDevice && w.current == w.models.count() / 2) {
            // The device is lost while the next model is read, and the frames find it lost with a model shown.
            w.losesDevice = false;
            print("model_viewer: losing the device at {}\n", w.models[w.current].name);
            prGpuDeviceSimulateLoss(w.device);
        }
        return;
    }
    stageDestroy(w.shown);
    w.shown = nullptr;
    c.settling = true;
}

// ---------------------------------------------------------------------------------------------------------------------
// The window

bool open(void*, PrAppWindow*, const PrAppFrame*) {
    return true;
}

PrAppOutput frame(void* context, PrAppWindow* window, const PrAppFrame* f) {
    Window& w = *static_cast<Window*>(context);
    if (w.captured.load() && (w.linearPath.size == 0 || w.linearWritten.load())) {
        prAppStop(w.app);
        return PrAppOutput{};
    }
    // A capture's frames come whether or not the display shows the window.
    if (w.capturePath.size != 0)
        prAppWindowRequestUnpacedFrame(window);
    // Frames continue while the device is being created. The window takes a copy of what is dropped on it.
    if (!openDevice(w)) {
        return PrAppOutput{
            .wantsFrame = w.device != nullptr && !prGpuDeviceIsReady(w.device),
            .dropOperation = PrAppDragOperation_Copy,
        };
    }
    prGpuSwapChainWait(w.swapChain);
    showNext(w);
    if (w.cycle.passes != 0)
        cycle(w);
    double time = now();
    OverlayContent content{
        .models = &w.models,
        .current = w.current,
        .shown = w.shown,
        .next = w.next,
        .waited = time - w.chosenAt,
        .paused = w.paused,
        .listsModels = w.listsModels,
        .extent = f->extent,
        .pixelRatio = f->display.pixelRatio,
    };
    if (time < w.noticeUntil)
        content.notice = w.notice;
    // A capture shows no times, so that two captures of one view can be equal.
    if (w.frameStats.hasAverages && w.capturePath.size == 0) {
        content.cpuMilliseconds = w.frameStats.cpuAverage;
        if (w.frameStats.hasGpuAverage)
            content.gpuMilliseconds = w.frameStats.gpuAverage;
        if (w.showsPasses)
            content.passes = w.frameStats.passAverages.span();
    }
    overlayRecord(w.overlay, content);
    float ratio = f->display.pixelRatio;
    PrUVec2 extent{uint32_t(f->extent.x * ratio + 0.5f), uint32_t(f->extent.y * ratio + 0.5f)};
    if (extent.x != 0 && extent.y != 0)
        render(w, extent, float(f->delta));
    frameStatsReport(w.frameStats, "model_viewer", w.device, pipelinesOf(w), w.printsStats);
    if (w.printsStats)
        reportProbes(w);
    return PrAppOutput{.wantsFrame = true, .dropOperation = PrAppDragOperation_Copy};
}

void keyDown(Window& w, uint32_t key) {
    // The keys of the list, and then the keys of the model shown, if the stage that is shown has one.
    if (key == PrAppKey_Left) {
        step(w, -1);
    } else if (key == PrAppKey_Right) {
        step(w, 1);
    } else if (key == PrAppKey_PageUp) {
        step(w, -10);
    } else if (key == PrAppKey_PageDown) {
        step(w, 10);
    } else if (key == PrAppKey_Home) {
        step(w, -int64_t(w.models.count()));
    } else if (key == PrAppKey_End) {
        step(w, int64_t(w.models.count()));
    } else if (key == PrAppKey_Tab) {
        w.listsModels = !w.listsModels;
    } else if (key == 'p' || key == 'P') {
        w.showsPasses = !w.showsPasses;
    } else if (key == 't' || key == 'T') {
        w.toneMap = PrRenderToneMap((w.toneMap + 1) % PrRenderToneMap_Count);
    } else if ((key == 'l' || key == 'L') && w.device != nullptr) {
        prGpuDeviceSimulateLoss(w.device);
    } else if (key == PrAppKey_Escape) {
        prAppStop(w.app);
    }
    if (w.shown == nullptr || w.shown->model == nullptr)
        return;
    const Stage& stage = *w.shown;
    uint32_t animations = prModelAnimationCount(stage.model);
    if (key == ' ') {
        w.paused = !w.paused;
    } else if (key == 'c' || key == 'C') {
        w.camera = (w.camera + 1) % (prModelCameraCount(stage.model) + 1);
    } else if ((key == 'a' || key == 'A') && animations != 0) {
        PrModelAnimationIndex following = (prModelPlacementAnimation(stage.placement) + 1) % animations;
        prModelPlacementSetAnimation(stage.placement, following, PrModelLoop_Repeat);
    }
}

void event(void* context, PrAppWindow*, const PrAppEvent* e) {
    Window& w = *static_cast<Window*>(context);
    switch (e->kind) {
        case PrAppEventKind_CloseRequested:
            prAppStop(w.app);
            break;
        case PrAppEventKind_PointerDown:
        case PrAppEventKind_PointerUp:
            if (e->pointer.button == 0)
                w.dragging = e->kind == PrAppEventKind_PointerDown;
            break;
        case PrAppEventKind_PointerMove:
            if (w.dragging)
                w.input.drag = w.input.drag + e->pointer.movement;
            break;
        case PrAppEventKind_Scroll:
            // A wheel's step is about 50 pixels of scrolling.
            w.input.wheel += prAppEventScrollPixels(e, 16).y / 50;
            break;
        case PrAppEventKind_KeyDown:
            keyDown(w, e->keyboard.key);
            break;
        case PrAppEventKind_Drop:
            // The files are read after the event, and the read keeps what was dropped until then.
            if (w.cycle.passes == 0)
                prAppDataReadFiles(w.app, e->drag.drop, addDropped, &w);
            break;
        default:
            break;
    }
}

// Opens the window. The window renders once the device is ready, and its close stops the application.
bool start(void* context, PrApp* app) {
    Window& w = *static_cast<Window*>(context);
    w.app = app;
    PrAppWindowDesc desc{
        .title = "Prax Model Viewer",
        .extent = {960, 640},
        .handler = {.context = &w, .open = open, .frame = frame, .event = event},
    };
    if (w.capturePath.size != 0)
        prAppTimerSet(app, kCaptureTimer, w.captureTimeout, 0);
    return prAppWindowCreate(app, &desc, &w.window) == PrStatus_Ok;
}

// Prints what a capture that timed out waits for.
void printCaptureWait(Window& w) {
    PrStringView waits = "its frame";
    if (w.swapChain == nullptr)
        waits = "the GPU device";
    else if (w.shown == nullptr || w.next != nullptr)
        waits = "the model to be read";
    else if (!stageIsLoaded(*w.shown))
        waits = "the model's meshes and textures to load";
    else if (!isSettled(w))
        waits = "the probe volume to settle";
    else if (w.captureRequested)
        waits = "the captured frame to be written";
    else if (w.pathtrace != nullptr)
        waits = "the path tracer's samples";
    printError("model_viewer: the capture timed out waiting for {}, after {} settled frames\n", waits, w.settledFrames);
}

void appEvent(void* context, PrApp* app, const PrAppEvent* e) {
    Window& w = *static_cast<Window*>(context);
    if (e->kind != PrAppEventKind_Timer || e->tag != kCaptureTimer || w.captured.load())
        return;
    printCaptureWait(w);
    w.captureFailed = true;
    prAppStop(app);
}

// Frees the stages, and then the device, which waits until the loader has freed them.
void shutdown(void* context, PrApp*) {
    Window& w = *static_cast<Window*>(context);
    stageDestroy(w.shown);
    stageDestroy(w.next);
    w.shown = nullptr;
    w.next = nullptr;
    closeDevice(w);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    static Window w;
    uint64_t animation = 0;
    uint64_t camera = UINT64_MAX;
    uint64_t passes = 0;
    double turn = double(kTurn);
    double tilt = double(kTilt);
    double zoom = 1;
    PrStringView model{};
    Array<PrStringView> paths;
    bool usage = false;
    for (int i = 1; i < argc && !usage; ++i) {
        PrStringView argument = argv[i];
        bool hasValue = i + 1 < argc;
        if (argument == "--slots") {
            w.slotsOnly = true;
        } else if (argument == "--visibility") {
            w.drawsVisbuffer = true;
        } else if (argument == "--deferred") {
            w.drawsGbuffer = true;
        } else if (argument == "--pathtrace") {
            w.drawsPathtrace = true;
        } else if (argument == "--samples" && hasValue) {
            PrStringView number = argv[++i];
            uint64_t samples = 0;
            usage = !prU64Parse(number.data, number.size, &samples, 10) || samples == 0 || samples > UINT32_MAX;
            w.captureSamples = uint32_t(samples);
        } else if (argument == "--estimator" && hasValue) {
            PrStringView name = argv[++i];
            const PrStringView names[] = {"combined", "samples", "rays"};
            usage = true;
            for (uint32_t k = 0; k < 3; ++k) {
                if (name == names[k]) {
                    w.estimator = PrRenderPathtraceEstimator(k);
                    usage = false;
                }
            }
        } else if (argument == "--light" && hasValue) {
            PrStringView name = argv[++i];
            const PrStringView names[] = {"all", "direct", "environment", "diffuse", "specular"};
            usage = true;
            for (uint32_t k = 0; k < 5; ++k) {
                if (name == names[k]) {
                    w.lightTerms = LightTerms(k);
                    usage = false;
                }
            }
        } else if (argument == "--probes" && hasValue) {
            PrStringView name = argv[++i];
            const PrStringView names[] = {"on", "off", "spheres", "kinds", "software", "offsets", "residuals"};
            usage = true;
            for (uint32_t k = 0; k < 7; ++k) {
                if (name == names[k]) {
                    w.probes = ProbeMode(k);
                    usage = false;
                }
            }
        } else if (argument == "--no-sun") {
            w.noSun = true;
        } else if (argument == "--exclude" && hasValue) {
            // A comma-separated list of the sources that light nothing.
            PrStringView list = argv[++i];
            const PrStringView names[] = {"lights", "sun", "environment"};
            size_t start = 0;
            while (start <= list.size && !usage) {
                size_t end = start;
                while (end < list.size && list.data[end] != ',')
                    ++end;
                PrStringView name{list.data + start, end - start};
                usage = true;
                for (uint32_t k = 0; k < 3; ++k) {
                    if (name == names[k]) {
                        w.excluded |= PrStageSourceFlags(1u << k);
                        usage = false;
                    }
                }
                start = end + 1;
            }
        } else if (argument == "--bounces" && hasValue) {
            PrStringView number = argv[++i];
            uint64_t bounces = 0;
            usage = !prU64Parse(number.data, number.size, &bounces, 10) || bounces == 0 || bounces > 64;
            w.maxBounces = uint32_t(bounces);
        } else if (argument == "--linear" && hasValue) {
            w.linearPath = argv[++i];
        } else if (argument == "--area-shadows") {
            w.areaShadows = true;
        } else if (argument == "--show" && hasValue) {
            PrStringView name = argv[++i];
            const PrStringView names[] = {"color", "samples", "ratio", "motion", "disocclusion", "history"};
            usage = true;
            for (uint32_t k = 0; k < 6; ++k) {
                if (name == names[k]) {
                    w.show = uint8_t(k);
                    usage = false;
                }
            }
        } else if (argument == "--ev100" && hasValue) {
            PrStringView number = argv[++i];
            usage = prF64ParsePrefix(number, &w.ev100) != number.size || w.ev100 < -100;
        } else if (argument == "--ground" && hasValue) {
            PrStringView number = argv[++i];
            double albedo = 0;
            usage = prF64ParsePrefix(number, &albedo) != number.size || albedo < 0 || albedo > 1;
            w.stageDesc.groundAlbedo = float(albedo);
        } else if (argument == "--environment" && hasValue) {
            w.environmentPath = argv[++i];
        } else if (argument == "--animation" && hasValue) {
            PrStringView number = argv[++i];
            usage = !prU64Parse(number.data, number.size, &animation, 10);
        } else if (argument == "--time" && hasValue) {
            PrStringView number = argv[++i];
            usage = prF64ParsePrefix(number, &w.seconds) != number.size;
        } else if (argument == "--camera" && hasValue) {
            PrStringView number = argv[++i];
            usage = !prU64Parse(number.data, number.size, &camera, 10);
        } else if (argument == "--turn" && hasValue) {
            PrStringView number = argv[++i];
            usage = prF64ParsePrefix(number, &turn) != number.size;
        } else if (argument == "--tilt" && hasValue) {
            PrStringView number = argv[++i];
            usage = prF64ParsePrefix(number, &tilt) != number.size;
        } else if (argument == "--zoom" && hasValue) {
            PrStringView number = argv[++i];
            usage = prF64ParsePrefix(number, &zoom) != number.size;
        } else if (argument == "--tone-map" && hasValue) {
            w.toneMap = prRenderToneMapFromName(argv[++i]);
            if (w.toneMap == PrRenderToneMap_Count) {
                printError("model_viewer: no tone map named {}\n", PrStringView{argv[i]});
                return 1;
            }
        } else if (argument == "--exposure" && hasValue) {
            PrStringView number = argv[++i];
            usage = prF64ParsePrefix(number, &w.exposure) != number.size || !(w.exposure > 0);
        } else if (argument == "--model" && hasValue) {
            model = argv[++i];
        } else if (argument == "--list") {
            w.listsModels = true;
        } else if (argument == "--cycle" && hasValue) {
            PrStringView number = argv[++i];
            usage = !prU64Parse(number.data, number.size, &passes, 10) || passes == 0 || passes > 1000;
        } else if (argument == "--skim") {
            w.cycle.skims = true;
        } else if (argument == "--lose-device") {
            w.losesDevice = true;
        } else if (argument == "--passes") {
            w.showsPasses = true;
        } else if (argument == "--stats") {
            w.printsStats = true;
        } else if (argument == "--capture" && hasValue) {
            w.capturePath = argv[++i];
        } else if (argument == "--capture-timeout" && hasValue) {
            PrStringView number = argv[++i];
            usage = prF64ParsePrefix(number, &w.captureTimeout) != number.size || !(w.captureTimeout > 0);
        } else if (argument.size != 0 && argument.data[0] != '-') {
            paths.push(argument);
        } else {
            usage = true;
        }
    }
    if (usage || paths.count() == 0) {
        printError("usage: model_viewer PATH... [--model NAME] [--list] [--slots] [--visibility] [--deferred] "
            "[--pathtrace] [--samples N] [--estimator combined|samples|rays] "
            "[--environment FILE] [--light TERMS] [--probes MODE] [--no-sun] [--exclude SOURCES] [--bounces N] "
            "[--area-shadows] [--show VIEW] [--ground ALBEDO] [--ev100 VALUE] [--tone-map NAME] [--exposure FACTOR] "
            "[--animation N] [--time SECONDS] [--camera N] [--turn RADIANS] [--tilt RADIANS] [--zoom FACTOR] "
            "[--lose-device] [--capture FILE] [--linear FILE] [--capture-timeout SECONDS] [--cycle PASSES] [--skim] "
            "[--stats] [--passes]\n"
            "    PATH is a glTF or USD file, or a directory that is searched for them\n");
        return 1;
    }
    w.animation = uint32_t(min(animation, uint64_t(UINT32_MAX)));
    w.modelCamera = uint32_t(min(camera, uint64_t(UINT32_MAX)));
    w.cycle.passes = uint32_t(passes);
    w.firstTurn = float(turn);
    w.firstTilt = prF32Clamp(float(tilt), -1.5f, 1.5f);
    w.firstZoom = prF32Clamp(float(zoom), 0.02f, 8);
    for (PrStringView path : paths) {
        if (modelListAdd(w.models, path) == kModelNone)
            printError("model_viewer: {} is not a .gltf or .glb file, or a directory that holds one\n", path);
    }
    if (w.models.count() == 0)
        return 1;
    uint32_t first = 0;
    if (model.size != 0)
        first = modelListFind(w.models, model);
    if (first == kModelNone) {
        printError("model_viewer: the list of {} models has none called or numbered {}\n", w.models.count(), model);
        return 1;
    }

    // The pool creates the device and loads each model's meshes and images, and the loader's own thread reads the
    // files, while the window opens and draws.
    w.loader.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, clamp(prThreadHardwareCount(), 3u, 9u) - 1);
    w.loader.serial = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
    w.compress = prCompressCodecSetCreateDefault();
    w.loader.images = prImageCodecSetCreateDefault(w.compress);
    // The formats read glTF and USD, and the textures KTX 2.0 through lib/ktx, which transcodes Basis Universal's
    // blocks for the device, and every other image through the codec.
    w.loader.formats = prModelFormatSetCreateDefault(w.compress);
    w.loader.textures = prTextureFormatSetCreateDefault(w.compress, w.loader.images, PrImageTextureColor_Stored);
    if (w.environmentPath.size != 0 && !openEnvironment(w, w.environmentPath))
        return 1;
    requestDevice(w);
    if (w.device == nullptr) {
        printError("model_viewer: the backend makes no device with these options\n");
        return 1;
    }
    overlayCreate(w.overlay);
    choose(w, first);

    PrApp* app = prAppCreate(PrAppBackend_Default, nullptr);
    prAppRun(app, {.context = &w, .start = start, .event = appEvent, .shutdown = shutdown});
    prAppDestroy(app);

    overlayDestroy(w.overlay);
    prTextureCacheDestroy(w.textures);
    prTextureSourceRelease(w.environment);
    prTextureFormatSetDestroy(w.loader.textures);
    prModelFormatSetDestroy(w.loader.formats);
    prImageCodecSetDestroy(w.loader.images);
    prCompressCodecSetDestroy(w.compress);
    prTaskPoolDestroy(w.loader.serial);
    prTaskPoolDestroy(w.loader.pool);
    return w.cycle.grew || w.captureFailed ? 1 : 0;
}
