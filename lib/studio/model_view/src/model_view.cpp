// Studio's model view: a model's asset drawn by lib/render through lib/model, on a stage (pr/stage.h), in a GPU view.

#include "pr/model_view.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/camera_orbit.h"
#include "pr/float.h"
#include "pr/geom.h"
#include "pr/gpu_graph.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_image.h"
#include "pr/kit_input.h"
#include "pr/kit_menu.h"
#include "pr/kit_text.h"
#include "pr/layout_query.h"
#include "pr/memory.h"
#include "pr/model.h"
#include "pr/model_shaders.h"
#include "pr/raw_array.h"
#include "pr/render.h"
#include "pr/render_content.h"
#include "pr/render_display.h"
#include "pr/render_forward.h"
#include "pr/render_frame.h"
#include "pr/render_mesh_content.h"
#include "pr/render_meter.h"
#include "pr/render_resource.h"
#include "pr/render_scene.h"
#include "pr/stage.h"
#include "pr/studio_app.h"
#include "pr/studio_window.h"
#include "pr/text_buffer.h"

namespace pr_impl {

// A model in the views' renderer, and the number of views that show it.
struct ModelViewModel {
    PrModel* model;
    uint32_t views;
};

// The renderer that every model view on a device shares: lib/render's, with Studio's material types, and its forward
// renderer. A serial tells one renderer from the next, which may be made at the same address. A model that several
// views show is populated once, and leaves the renderer with the last of them.
struct ModelViewRenderer {
    PrRender* render;
    PrRenderForward* forward;
    uint64_t serial;
    RawArray<ModelViewModel> models;
};

namespace {

// The height of the bar of the controls, in px.
constexpr float kBarHeight = 32;

// How far a press may move, in px, and still be a click that picks rather than a drag that turns the camera.
constexpr float kClickSlop = 4;

// Where the orbit camera starts: its turn about the y axis and its tilt above the asset's center, in radians.
constexpr float kTurn = 0.25f;
constexpr float kTilt = 0.2f;

// The exposure at which the ACES curve shows middle gray as middle gray.
constexpr float kAcesExposure = 1.45f;

// The EV100 of a clear day, which a manual exposure starts at.
constexpr float kClearDayEv100 = 15;

// The pixels of a wheel's scroll that move the camera by one step (PrCameraInput::wheel).
constexpr float kWheelStep = 50;

// The names of the choices of the lighting, by their values.
constexpr PrStringView kEnvironmentNames[PrModelViewEnvironment_Count] = {"asset", "sky", "none"};
constexpr PrStringView kExposureNames[PrModelViewExposure_Count] = {"scene", "image", "manual"};

// The width of the lighting's popover, in px.
constexpr float kLightingWidth = 320;

// The color of the highlight of the selection, linear.
constexpr PrColor kHighlight{1.0f, 0.42f, 0.08f, 1};

// The serial of the last renderer that was made.
Atomic<uint64_t> gRendererSerial;

struct ModelView {
    PrKit* kit;
    PrStudioWindowGpuView* PR_NULLABLE gpuView;     // of the window that shows the view, if the host gave one
    PrModelViewRenderer* PR_NULLABLE hostRenderer;  // the renderer that a host without an application gives

    // The asset, which the host owns, the view's placement of it, and whether the view has given the model its defaults
    // since its description arrived.
    PrModel* PR_NULLABLE model;
    PrModelPlacement* PR_NULLABLE placement;
    bool described;

    // The renderer that the view draws with, the serial of the renderer that the view's resources are in, and what the
    // view keeps in it: its scene, its stage, the highlight's material and the meter of its image.
    ModelViewRenderer* PR_NULLABLE renderer;
    uint64_t serial;
    PrGpuDevice* PR_NULLABLE device;
    PrRenderScene scene;
    PrRenderContent* PR_NULLABLE content;   // the scene's mesh content
    PrStage* PR_NULLABLE stage;
    PrRenderMaterial highlight;
    PrRenderMeter meter;

    // The camera and the controls.
    uint32_t camera;
    PrCameraOrbit orbit;
    uint64_t fitted;                // the stage's revision that the orbit last fitted
    PrCameraInput input;            // what the rounds since the last render gathered
    PrModelAnimationIndex animation;
    bool playing;
    PrRenderToneMap toneMap;
    PrModelViewLighting lighting;
    bool showsGround;
    PrModelNodeIndex selection;

    // What a click picked in the round of the last prModelViewFrame, if `clicked`.
    PrModelPick picked;
    bool clicked;

    // The texture that the view renders into, at the extent of the last render, which the view holds a reference to,
    // whether what it shows changed since, and the progress of loading that it showed.
    PrGpuTexture texture;
    PrUVec2 textureExtent;
    bool dirty;
    PrModelProgress progress;

    // The host's time of the last update, in seconds, from which the next update advances, unless no update came yet.
    double updated;
    bool timed;
    uint64_t renders;
    float ev100;                    // of the last render
};

// Returns the stage's lighting of the view's.
PrStageLighting stageLighting(const PrModelViewLighting& l) {
    constexpr PrStageEnvironment kEnvironments[PrModelViewEnvironment_Count] = {
        PrStageEnvironment_Asset, PrStageEnvironment_Stage, PrStageEnvironment_None,
    };
    constexpr PrStageExposure kExposures[PrModelViewExposure_Count] = {
        PrStageExposure_Auto, PrStageExposure_Meter, PrStageExposure_Manual,
    };
    PrStageLighting lighting{
        .environment = kEnvironments[l.environment],
        .environmentStops = l.environmentStops,
        .lightStops = l.lightStops,
        .emission = PrStageEmission_Luminance,
        .exposure = kExposures[l.exposure],
        .ev100 = l.ev100,
    };
    if (l.emission == PrRenderEmission_Display)
        lighting.emission = PrStageEmission_Display;
    return lighting;
}

// Gives the stage the view's lighting, and its ground.
void applyLighting(ModelView* v) {
    if (v->model != nullptr)
        prModelSetEmission(v->model, v->lighting.emission);
    if (v->stage == nullptr)
        return;
    PrStageLighting lighting = stageLighting(v->lighting);
    prStageSetLighting(v->stage, &lighting);
    prStageSetGround(v->stage, v->showsGround);
}

// Frees what the view made in its renderer. The model stays in the renderer: another view may show it.
void leaveRenderer(ModelView* v) {
    if (v->renderer != nullptr) {
        PrRender* render = v->renderer->render;
        prStageDestroy(v->stage);
        prModelPlacementDestroy(v->placement);
        prRenderMeterDestroy(render, v->meter);
        prRenderMaterialDestroy(render, v->highlight);
        prRenderContentDestroy(v->content);
        prRenderSceneDestroy(render, v->scene);
        // The last view of the model in the renderer takes it out.
        RawArray<ModelViewModel>& models = v->renderer->models;
        for (uint32_t i = 0; i < models.count; ++i) {
            if (models.data[i].model != v->model || --models.data[i].views != 0)
                continue;
            prModelPopulate(v->model, nullptr);
            models.erase(i);
            break;
        }
    }
    if (v->device != nullptr)
        prGpuTextureRelease(v->device, v->texture);
    v->stage = nullptr;
    v->placement = nullptr;
    v->content = nullptr;
    v->renderer = nullptr;
    v->device = nullptr;
    v->serial = 0;
    v->texture = PrGpuTexture{};
    v->textureExtent = PrUVec2{};
}

// Puts the view in `renderer`: its scene, the model populated once in the renderer, the view's placement of it, and the
// stage that presents it. A renderer that is not the one that the view's resources are in replaces it.
void enterRenderer(ModelView* v, ModelViewRenderer* renderer, PrGpuDevice* device) {
    if (v->renderer == renderer && v->serial == renderer->serial)
        return;
    leaveRenderer(v);
    v->renderer = renderer;
    v->serial = renderer->serial;
    v->device = device;
    PrRender* render = renderer->render;
    v->scene = prRenderSceneCreate(render);
    v->content = prRenderMeshContentCreate(render, v->scene);
    v->highlight = prRenderMaterialCreate(render);
    PrRenderKhronosPbrMaterial lit = prRenderKhronosPbrMaterialDefault();
    lit.baseColor = kHighlight;
    lit.metallic = 0;
    lit.emissive = PrVec3{kHighlight.r * 0.25f, kHighlight.g * 0.25f, kHighlight.b * 0.25f};
    prRenderMaterialSetKhronosPbr(render, v->highlight, &lit);
    v->meter = prRenderMeterCreate(render);
    bool shown = false;
    for (ModelViewModel& known : renderer->models.span()) {
        if (known.model == v->model) {
            ++known.views;
            shown = true;
        }
    }
    if (!shown) {
        prModelPopulate(v->model, render);
        renderer->models.push(ModelViewModel{v->model, 1});
    }
    PrModelPlacementDesc placed = prModelPlacementDescDefault(v->scene);
    v->placement = prModelPlacementCreate(v->model, &placed);
    PrStageDesc stage = prStageDescDefault();
    stage.probeShaders = prModelProbeShaders();
    v->stage = prStageCreate(render, v->scene, &stage);
    prStageAdd(v->stage, v->placement);
    prStageSetMeter(v->stage, v->meter);
    applyLighting(v);
    if (v->animation != kPrModelAnimationNone)
        prModelPlacementSetAnimation(v->placement, v->animation, PrModelLoop_Repeat);
    v->fitted = 0;
}

// Gives the view its model's defaults once its description has arrived: its lighting and its first animation. A model
// that is opened arrives later than the view takes it.
void describeModel(ModelView* v) {
    if (v->described || v->model == nullptr || prModelSource(v->model) == nullptr)
        return;
    v->described = true;
    v->lighting = prModelViewLightingDefault(v->model);
    if (prModelAnimationCount(v->model) != 0) {
        v->animation = 0;
        v->playing = true;
        if (v->placement != nullptr)
            prModelPlacementSetAnimation(v->placement, 0, PrModelLoop_Repeat);
    }
    applyLighting(v);
    v->dirty = true;
}

// Returns the view's camera for a target whose width over its height is `aspect`.
PrCamera cameraOf(ModelView* v, float aspect) {
    if (v->camera != 0 && v->placement != nullptr)
        return prModelPlacementCamera(v->placement, v->camera - 1, aspect);
    return prCameraOrbitCamera(&v->orbit, aspect);
}

// Returns what shows at `point`, in px from the top left of the view's asset of `extent` px, with a node of
// kPrModelNodeNone if the point shows nothing of the asset.
PrModelPick pickAt(ModelView* v, PrVec2 point, PrVec2 extent) {
    PrModelPick pick{.node = kPrModelNodeNone, .mesh = kPrModelMeshNone, .part = kPrModelPartNone};
    PrCameraRay ray{};
    if (v->placement == nullptr || extent.x <= 0 || extent.y <= 0)
        return pick;
    PrCamera camera = cameraOf(v, extent.x / extent.y);
    if (!prCameraRayAt(&camera, point, extent, &ray))
        return pick;
    PrMeshRay mesh{.origin = ray.origin, .tMin = 0, .direction = ray.direction, .tMax = kPrF32Max};
    if (!prModelPlacementPick(v->placement, mesh, &pick))
        pick = PrModelPick{.node = kPrModelNodeNone, .mesh = kPrModelMeshNone, .part = kPrModelPartNone};
    return pick;
}

bool sameProgress(const PrModelProgress& a, const PrModelProgress& b) {
    return a.imagesReady == b.imagesReady && a.imagesFailed == b.imagesFailed && a.meshesReady == b.meshesReady &&
        a.meshesFailed == b.meshesFailed;
}

void setCamera(ModelView* v, uint32_t camera) {
    if (v->model == nullptr || camera > prModelCameraCount(v->model))
        camera = 0;
    v->dirty = v->dirty || v->camera != camera;
    v->camera = camera;
}

void setAnimation(ModelView* v, PrModelAnimationIndex animation) {
    if (v->model == nullptr)
        return;
    if (animation != kPrModelAnimationNone && animation >= prModelAnimationCount(v->model))
        animation = kPrModelAnimationNone;
    v->animation = animation;
    v->playing = animation != kPrModelAnimationNone;
    if (v->placement != nullptr)
        prModelPlacementSetAnimation(v->placement, animation, PrModelLoop_Repeat);
    v->dirty = true;
}

void setPlaying(ModelView* v, bool playing) {
    v->playing = playing && v->animation != kPrModelAnimationNone;
    v->dirty = true;
}

// The renderer of the views on an application's device (prStudioAppDeviceObject).
void* PR_NULLABLE createShared(PrGpuDevice* device, PrTextureCache* PR_NULLABLE textures, PrTaskPool* PR_NULLABLE pool) {
    PrModelViewRenderer* renderer = nullptr;
    return prModelViewRendererCreate(device, textures, pool, &renderer) == PrStatus_Ok ? renderer : nullptr;
}

constexpr PrStudioAppDeviceObjectType kSharedRenderer{
    .create = createShared,
    .destroy = [](void* object) { prModelViewRendererDestroy(static_cast<PrModelViewRenderer*>(object)); },
    .frameBegin = [](void* object) { prModelViewRendererFrameBegin(static_cast<PrModelViewRenderer*>(object)); },
};

PrStringView toneMapLabel(PrRenderToneMap toneMap) {
    switch (toneMap) {
        case PrRenderToneMap_Neutral:
            return "Neutral";
        case PrRenderToneMap_AcesChannels:
            return "ACES, channels";
        default:
            return "ACES, luminance";
    }
}

// Appends a number with one decimal and a sign, then a unit.
void appendStops(PrTextBuffer* text, float value, PrStringView unit) {
    float tenths = prF32Round(value * 10);
    prTextBufferAppend(text, tenths < 0 ? "-" : tenths > 0 ? "+" : "");
    uint64_t whole = uint64_t(prF32Abs(tenths));
    prTextBufferAppendU64(text, whole / 10, 10);
    prTextBufferAppend(text, ".");
    prTextBufferAppendU64(text, whole % 10, 10);
    prTextBufferAppend(text, unit);
}

// Declares a row of the lighting's popover: a label that shows `value` in stops after `name`, and a slider of it
// between `min` and `max`. Returns true if the slider changed the value.
bool stopsRow(ModelView* v, PrLayoutNode parent, PrStringView name, float* value, float min, float max, bool disabled) {
    PrKit* kit = v->kit;
    PrTextBuffer text = {};
    prTextBufferAppend(&text, name);
    prTextBufferAppend(&text, " ");
    appendStops(&text, *value, " EV");
    PrLayoutNode row = prKitInspectorRow(kit, parent, {.label = prTextBufferView(&text)}, {});
    prTextBufferReset(&text);
    float before = *value;
    PrKitSlider slider{.value = prKitScalarF32(value), .min = double(min), .max = double(max), .disabled = disabled};
    prKitSlider(kit, row, slider, {.size = PrKitControlSize_Sm});
    return *value != before;
}

// Declares the controls of the lighting under `parent`, the popover of the bar's Light button.
void buildLighting(ModelView* v, PrLayoutNode parent) {
    PrKit* kit = v->kit;
    PrModelViewLighting& l = v->lighting;
    PrKitChoiceStyle small{.size = PrKitControlSize_Sm};
    PrModelLightingFlags brings = prModelLighting(v->model);
    bool changed = false;

    PrLayoutNode environment = prKitInspectorRow(kit, parent, {.label = "Environment"}, {});
    PrLayoutNode sources = prKitSegmented(kit, environment, {}, small);
    constexpr PrStringView kEnvironmentLabels[PrModelViewEnvironment_Count] = {"Asset", "Sky", "None"};
    for (PrModelViewEnvironment i = 0; i < PrModelViewEnvironment_Count; ++i) {
        bool absent = i == PrModelViewEnvironment_Asset && (brings & PrModelLightingFlag_Environment) == 0;
        PrKitChoice choice{.label = kEnvironmentLabels[i], .selected = l.environment == i, .disabled = absent};
        if (prKitActivated(kit, prKitSegment(kit, sources, choice))) {
            changed = changed || l.environment != i;
            l.environment = i;
        }
    }
    changed |= stopsRow(v, parent, "Environment", &l.environmentStops, -8, 16,
        l.environment == PrModelViewEnvironment_None);
    changed |= stopsRow(v, parent, "Asset lights", &l.lightStops, -16, 8, (brings & PrModelLightingFlag_Lights) == 0);

    PrLayoutNode emission = prKitInspectorRow(kit, parent, {.label = "Emission"}, {});
    PrLayoutNode units = prKitSegmented(kit, emission, {}, small);
    constexpr PrStringView kEmissionLabels[PrRenderEmission_Count] = {"Nits", "Display"};
    for (PrRenderEmission i = 0; i < PrRenderEmission_Count; ++i) {
        PrKitChoice choice{.label = kEmissionLabels[i], .selected = l.emission == i};
        if (prKitActivated(kit, prKitSegment(kit, units, choice))) {
            changed = changed || l.emission != i;
            l.emission = i;
        }
    }

    PrLayoutNode exposure = prKitInspectorRow(kit, parent, {.label = "Exposure"}, {});
    PrLayoutNode modes = prKitSegmented(kit, exposure, {}, small);
    constexpr PrStringView kExposureLabels[PrModelViewExposure_Count] = {"Lights", "Image", "Manual"};
    for (PrModelViewExposure i = 0; i < PrModelViewExposure_Count; ++i) {
        PrKitChoice choice{.label = kExposureLabels[i], .selected = l.exposure == i};
        if (prKitActivated(kit, prKitSegment(kit, modes, choice))) {
            // A manual exposure starts where the meter was, so that choosing it changes nothing at once.
            if (i == PrModelViewExposure_Manual && l.exposure != i)
                l.ev100 = prF32Round(v->ev100 * 10) / 10;
            changed = changed || l.exposure != i;
            l.exposure = i;
        }
    }
    // The EV100 shows the meter's while a meter chooses it.
    bool manual = l.exposure == PrModelViewExposure_Manual;
    float shown = manual ? l.ev100 : v->ev100;
    PrTextBuffer text = {};
    prTextBufferAppend(&text, "EV100 ");
    appendStops(&text, shown, "");
    PrLayoutNode ev = prKitInspectorRow(kit, parent, {.label = prTextBufferView(&text)}, {});
    prTextBufferReset(&text);
    float before = l.ev100;
    PrKitSlider slider{.value = prKitScalarF32(&l.ev100), .min = -4, .max = 20, .disabled = !manual};
    prKitSlider(kit, ev, slider, {.size = PrKitControlSize_Sm});
    changed |= l.ev100 != before;
    changed |= stopsRow(v, parent, "Compensation", &l.compensation, -4, 4, false);
    v->dirty = v->dirty || changed;
}

// Declares the bar of the controls under `parent`.
void buildBar(ModelView* v, PrLayoutNode parent) {
    PrKit* kit = v->kit;
    PrKitBoxStyle row{
        .direction = PrKitDirection_Row,
        .align = PrKitAlign_Center,
        .gap = 6,
        .padding = prKitEdgesAll(4),
        .place = {.height = prKitPx(kBarHeight), .flex = PrKitFlex_Fixed},
    };
    PrLayoutNode bar = prKitBox(kit, parent, {}, row);
    PrKitChoiceStyle small{.size = PrKitControlSize_Sm};

    PrTextBuffer text = {};

    // The camera: the orbit camera, or one of the model's.
    uint32_t cameras = prModelCameraCount(v->model);
    if (v->camera == 0) {
        prTextBufferAppend(&text, "Orbit");
    } else {
        PrModelNodeIndex node = prModelCameraNode(v->model, v->camera - 1);
        PrStringView name = prModelNodeName(v->model, node);
        if (name.size != 0)
            prTextBufferAppend(&text, name);
        else
            prTextBufferAppend(&text, "Camera");
    }
    PrLayoutNode camera = prKitSelect(kit, bar, {.label = prTextBufferView(&text), .disabled = cameras == 0}, small);
    prTextBufferClear(&text);
    if (PrLayoutNode menu = prKitSelectMenu(kit, camera); menu != kPrLayoutNodeNone) {
        for (uint32_t i = 0; i <= cameras; ++i) {
            if (i == 0) {
                prTextBufferAppend(&text, "Orbit");
            } else {
                PrStringView name = prModelNodeName(v->model, prModelCameraNode(v->model, i - 1));
                prTextBufferAppend(&text, name.size != 0 ? name : PrStringView("Camera"));
            }
            PrKitMenuItem item{.text = prTextBufferView(&text), .checked = v->camera == i};
            if (prKitActivated(kit, prKitMenuItem(kit, menu, item, {})))
                setCamera(v, i);
            prTextBufferClear(&text);
        }
    }

    // The animation, and whether it plays.
    uint32_t animations = prModelAnimationCount(v->model);
    if (v->animation == kPrModelAnimationNone) {
        prTextBufferAppend(&text, animations == 0 ? "No animation" : "Rest pose");
    } else {
        PrStringView name = prModelAnimationName(v->model, v->animation);
        prTextBufferAppend(&text, name.size != 0 ? name : PrStringView("Animation"));
    }
    PrLayoutNode animation = prKitSelect(kit, bar, {.label = prTextBufferView(&text), .disabled = animations == 0}, small);
    prTextBufferClear(&text);
    if (PrLayoutNode menu = prKitSelectMenu(kit, animation); menu != kPrLayoutNodeNone) {
        PrKitMenuItem rest{.text = "Rest pose", .checked = v->animation == kPrModelAnimationNone};
        if (prKitActivated(kit, prKitMenuItem(kit, menu, rest, {})))
            setAnimation(v, kPrModelAnimationNone);
        for (uint32_t i = 0; i < animations; ++i) {
            PrStringView name = prModelAnimationName(v->model, i);
            if (name.size != 0) {
                prTextBufferAppend(&text, name);
            } else {
                prTextBufferAppend(&text, "Animation ");
                prTextBufferAppendU64(&text, i, 10);
            }
            PrKitMenuItem item{.text = prTextBufferView(&text), .checked = v->animation == i};
            if (prKitActivated(kit, prKitMenuItem(kit, menu, item, {})))
                setAnimation(v, i);
            prTextBufferClear(&text);
        }
    }
    PrKitButtonStyle ghost{.variant = PrKitButtonVariant_Ghost, .size = PrKitControlSize_Sm};
    PrKitButton play{
        .icon = PrStudioIconKind(v->playing ? PrStudioIconKind_Pause : PrStudioIconKind_Play),
        .disabled = v->animation == kPrModelAnimationNone,
    };
    if (prKitActivated(kit, prKitButton(kit, bar, play, ghost)))
        setPlaying(v, !v->playing);

    // The display: the tone map, the exposure, and the ground.
    PrLayoutNode toneMap = prKitSelect(kit, bar, {.label = toneMapLabel(v->toneMap)}, small);
    if (PrLayoutNode menu = prKitSelectMenu(kit, toneMap); menu != kPrLayoutNodeNone) {
        for (uint32_t i = 0; i < PrRenderToneMap_Count; ++i) {
            PrKitMenuItem item{.text = toneMapLabel(PrRenderToneMap(i)), .checked = v->toneMap == i};
            if (prKitActivated(kit, prKitMenuItem(kit, menu, item, {}))) {
                v->toneMap = PrRenderToneMap(i);
                v->dirty = true;
            }
        }
    }
    PrKitButton light{.text = "Light", .icon = PrStudioIconKind_Light};
    PrLayoutNode trigger = prKitButton(kit, bar, light, ghost);
    if (prKitActivated(kit, trigger))
        prKitToggleOpen(kit, trigger);
    PrLayoutNode popover = prKitPopover(kit, trigger, {}, {.offset = {0, 2}, .minWidth = kLightingWidth});
    if (popover != kPrLayoutNodeNone)
        buildLighting(v, popover);
    PrKitButton ground{.text = "Ground", .selected = v->showsGround};
    if (prKitActivated(kit, prKitButton(kit, bar, ground, ghost))) {
        v->showsGround = !v->showsGround;
        v->dirty = true;
    }
    prTextBufferReset(&text);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrModelView : ModelView {};
struct PrModelViewRenderer : ModelViewRenderer {};

PrStatus prModelViewRendererCreate(PrGpuDevice* device, PrTextureCache* PR_NULLABLE textures,
        PrTaskPool* PR_NULLABLE pool, PrModelViewRenderer* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrRenderOptions options = prRenderOptionsDefault();
    options.shaders = prModelShaderSet();
    // The stage lights a model with a probe volume, whose rays need the meshes kept for rays.
    options.rayTracing = PrRenderRayTracing_Auto;
    options.textures = textures != nullptr && prTextureCacheDevice(textures) == device ? textures : nullptr;
    options.tasks = pool;
    PrRender* render = nullptr;
    PrStatus status = prRenderCreate(device, &options, &render);
    if (status != PrStatus_Ok)
        return status;
    PrRenderForward* forward = nullptr;
    status = prRenderForwardCreate(render, prModelForwardShaders(), &forward);
    if (status != PrStatus_Ok) {
        prRenderDestroy(render);
        return status;
    }
    PrModelViewRenderer* renderer = allocZeroed<PrModelViewRenderer>();
    renderer->render = render;
    renderer->forward = forward;
    renderer->serial = gRendererSerial.fetchAdd(1) + 1;
    *out = renderer;
    return PrStatus_Ok;
}

void prModelViewRendererDestroy(PrModelViewRenderer* PR_NULLABLE renderer) {
    if (renderer == nullptr)
        return;
    PR_ASSERT(renderer->models.count == 0);
    renderer->models.reset();
    prRenderForwardDestroy(renderer->forward);
    prRenderDestroy(renderer->render);
    prMemoryFree(renderer);
}

void prModelViewRendererFrameBegin(PrModelViewRenderer* renderer) {
    prRenderFrameBegin(renderer->render);
}

PrRender* prModelViewRendererRender(const PrModelViewRenderer* renderer) {
    return renderer->render;
}

PrRenderForward* prModelViewRendererForward(const PrModelViewRenderer* renderer) {
    return renderer->forward;
}

uint64_t prModelViewRendererSerial(const PrModelViewRenderer* renderer) {
    return renderer->serial;
}

PrModelView* prModelViewCreate(const PrModelViewDesc* desc) {
    PrModelView* view = allocZeroed<PrModelView>();
    view->kit = desc->kit;
    if (desc->window != nullptr) {
        PrStudioWindowGpuViewDesc gpu{
            .render = [](void* PR_NULLABLE context, const PrStudioWindowRender* render) {
                return prModelViewRender(static_cast<PrModelView*>(context), render);
            },
            .lost = [](void* PR_NULLABLE context, PrGpuDevice*) {
                prModelViewDeviceLost(static_cast<PrModelView*>(context));
            },
            .context = view,
        };
        view->gpuView = prStudioWindowGpuViewCreate(desc->window, &gpu);
    }
    view->animation = kPrModelAnimationNone;
    view->selection = kPrModelNodeNone;
    view->toneMap = PrRenderToneMap_AcesLuminance;
    view->lighting = prModelViewLightingDefault(nullptr);
    view->showsGround = true;
    view->orbit = prCameraOrbitDefault();
    view->orbit.halfLife = 0;
    return view;
}

void prModelViewDestroy(PrModelView* PR_NULLABLE view) {
    if (view == nullptr)
        return;
    leaveRenderer(view);
    prStudioWindowGpuViewDestroy(view->gpuView);
    prMemoryFree(view);
}

void prModelViewSetModel(PrModelView* view, PrModel* PR_NULLABLE model) {
    leaveRenderer(view);
    view->model = model;
    view->described = false;
    view->camera = 0;
    view->orbit = prCameraOrbitDefault();
    view->orbit.halfLife = 0;
    view->orbit.yaw = kTurn;
    view->orbit.pitch = kTilt;
    view->fitted = 0;
    view->animation = kPrModelAnimationNone;
    view->playing = false;
    view->selection = kPrModelNodeNone;
    view->dirty = true;
    describeModel(view);
}

void prModelViewSetRenderer(PrModelView* view, PrModelViewRenderer* PR_NULLABLE renderer) {
    view->hostRenderer = renderer;
    view->dirty = true;
}

PrModelViewRenderer* PR_NULLABLE prModelViewRenderer(const PrModelView* view) {
    return static_cast<PrModelViewRenderer*>(view->renderer);
}

const PrModel* PR_NULLABLE prModelViewModel(const PrModelView* view) {
    return view->model;
}

void prModelViewSetSelection(PrModelView* view, PrModelNodeIndex node) {
    if (view->model == nullptr || node >= prModelNodeCount(view->model))
        node = kPrModelNodeNone;
    view->dirty = view->dirty || view->selection != node;
    view->selection = node;
}

void prModelViewSetCamera(PrModelView* view, uint32_t camera) {
    setCamera(view, camera);
}

uint32_t prModelViewCamera(const PrModelView* view) {
    return view->camera;
}

void prModelViewSetAnimation(PrModelView* view, PrModelAnimationIndex animation) {
    setAnimation(view, animation);
}

PrModelAnimationIndex prModelViewAnimation(const PrModelView* view) {
    return view->animation;
}

void prModelViewSetPlaying(PrModelView* view, bool playing) {
    setPlaying(view, playing);
}

bool prModelViewPlaying(const PrModelView* view) {
    return view->playing;
}

PrModelViewLighting prModelViewLightingDefault(const PrModel* PR_NULLABLE model) {
    PrModelLightingFlags brings = model != nullptr ? prModelLighting(model) : 0;
    bool environment = (brings & PrModelLightingFlag_Environment) != 0;
    bool lights = (brings & PrModelLightingFlag_Lights) != 0;
    PrModelViewLighting lighting{
        .environment = PrModelViewEnvironment_None,
        .emission = PrRenderEmission(environment || lights ? PrRenderEmission_Luminance : PrRenderEmission_Display),
        .exposure = PrModelViewExposure_Scene,
        .ev100 = kClearDayEv100,
    };
    if (environment)
        lighting.environment = PrModelViewEnvironment_Asset;
    else if (!lights)
        lighting.environment = PrModelViewEnvironment_Sky;
    return lighting;
}

PrModelViewLighting prModelViewLighting(const PrModelView* view) {
    return view->lighting;
}

void prModelViewSetLighting(PrModelView* view, const PrModelViewLighting* lighting) {
    PR_ASSERT(lighting->environment < PrModelViewEnvironment_Count);
    PR_ASSERT(lighting->exposure < PrModelViewExposure_Count && lighting->emission < PrRenderEmission_Count);
    view->lighting = *lighting;
    applyLighting(view);
    view->dirty = true;
}

float prModelViewEv100(const PrModelView* view) {
    return view->ev100;
}

PrModelViewEnvironment prModelViewEnvironmentFromName(PrStringView name) {
    for (PrModelViewEnvironment i = 0; i < PrModelViewEnvironment_Count; ++i) {
        if (prAsciiEqualsFold(kEnvironmentNames[i], name))
            return i;
    }
    return PrModelViewEnvironment_Count;
}

PrStringView prModelViewEnvironmentName(PrModelViewEnvironment environment) {
    return environment < PrModelViewEnvironment_Count ? kEnvironmentNames[environment] : PrStringView{};
}

PrModelViewExposure prModelViewExposureFromName(PrStringView name) {
    for (PrModelViewExposure i = 0; i < PrModelViewExposure_Count; ++i) {
        if (prAsciiEqualsFold(kExposureNames[i], name))
            return i;
    }
    return PrModelViewExposure_Count;
}

PrStringView prModelViewExposureName(PrModelViewExposure exposure) {
    return exposure < PrModelViewExposure_Count ? kExposureNames[exposure] : PrStringView{};
}

PrModelViewOrbit prModelViewOrbit(const PrModelView* view) {
    float fit = view->orbit.fitDistance > 0 ? view->orbit.fitDistance : 1;
    return PrModelViewOrbit{.turn = view->orbit.yaw, .tilt = view->orbit.pitch, .zoom = view->orbit.distance / fit};
}

void prModelViewSetOrbit(PrModelView* view, PrModelViewOrbit orbit) {
    PrCameraOrbit& o = view->orbit;
    float fit = o.fitDistance > 0 ? o.fitDistance : 1;
    o.yaw = orbit.turn;
    o.pitch = orbit.tilt;
    o.distance = orbit.zoom * fit;
    prCameraOrbitAdvance(&o, nullptr, 0);
    view->dirty = true;
}

bool prModelViewPicked(const PrModelView* view, PrModelPick* out) {
    if (!view->clicked)
        return false;
    *out = view->picked;
    return true;
}

uint64_t prModelViewRenders(const PrModelView* view) {
    return view->renders;
}

void prModelViewDeviceLost(PrModelView* view) {
    leaveRenderer(view);
    view->dirty = true;
}

void prModelViewUpdate(PrModelView* view, double time) {
    ModelView* v = view;
    // The host's clock never goes back, and the first update advances nothing.
    float seconds = v->timed && time > v->updated ? float(time - v->updated) : 0.0f;
    if (!v->timed || time > v->updated)
        v->updated = time;
    v->timed = true;
    if (v->model == nullptr)
        return;
    prModelUpdate(v->model);
    describeModel(v);
    if (v->placement == nullptr)
        return;
    if (v->playing && v->animation != kPrModelAnimationNone)
        prModelPlacementAdvance(v->placement, seconds);
    PrRenderMaterial highlight = v->selection != kPrModelNodeNone ? v->highlight : PrRenderMaterial{};
    prModelPlacementSetHighlight(v->placement, v->selection, highlight);
    applyLighting(v);
    // The placement writes its pose to the scene, and the stage follows it.
    prModelUpdate(v->model);
    prStageUpdate(v->stage, seconds);
    // The orbit frames the stage whenever its sphere changes, and takes the input of the rounds since the last update.
    PrSphere sphere{};
    if (prStageRevision(v->stage) != v->fitted && prStageSphere(v->stage, &sphere)) {
        PrModelViewOrbit kept = prModelViewOrbit(view);
        prCameraOrbitFit(&v->orbit, sphere);
        if (v->fitted != 0)
            prModelViewSetOrbit(view, kept);
        v->fitted = prStageRevision(v->stage);
    }
    prCameraOrbitAdvance(&v->orbit, &v->input, seconds);
    v->input = PrCameraInput{};
}

PrStudioWindowGpuOutput prModelViewRender(PrModelView* view, const PrStudioWindowRender* render) {
    ModelView* v = view;
    // The renderer is the application's, which every view on the device shares, or the one that the host gave.
    ModelViewRenderer* renderer = v->hostRenderer;
    if (render->app != nullptr)
        renderer = static_cast<PrModelViewRenderer*>(prStudioAppDeviceObject(render->app, &kSharedRenderer));
    if (v->model == nullptr || renderer == nullptr || render->extent.x == 0 || render->extent.y == 0)
        return PrStudioWindowGpuOutput{};
    // A view that enters a renderer in this frame commits its scene after the frame began, so the next frame renders it
    // again (prModelViewUpdate).
    bool entering = v->renderer != renderer || v->serial != renderer->serial;
    enterRenderer(v, renderer, render->device);
    if (entering)
        prModelViewUpdate(view, v->updated);
    PrRender* r = renderer->render;
    // The frame draws what loaded before the window's frame began. A part that loads after this differs from the
    // progress that the render records, so the next build renders the view again (prModelViewFrame).
    PrModelProgress drawn = prModelProgress(v->model);
    PrRenderContentFrame* content = prRenderContentPrepare(v->content, render->graph, nullptr, 0);
    PrStageFrame lit{};
    prStageFrame(v->stage, render->graph, content, &lit);
    v->ev100 = lit.ev100;
    PrRenderForwardViewDesc desc = prRenderForwardViewDescDefault();
    desc.camera = cameraOf(v, float(render->extent.x) / float(render->extent.y));
    desc.extent = render->extent;
    desc.exposure = lit.exposure;
    PrRenderForwardDesc frame = prRenderForwardDescDefault();
    frame.contents = &content;
    frame.contentCount = 1;
    frame.lights = lit.lights;
    frame.environment = lit.environment;
    frame.time = lit.time;
    frame.probes = lit.probes;
    frame.views = &desc;
    frame.viewCount = 1;
    PrRenderForwardViewTextures textures{};
    prRenderForwardAdd(renderer->forward, render->graph, &frame, &textures);
    if (v->lighting.exposure == PrModelViewExposure_Image)
        prRenderMeterAdd(r, render->graph, v->meter, textures.color, desc.extent, desc.exposure);

    // The view's texture holds half floats, so that what lib/draw composes keeps the values that the display draw
    // writes, above SDR white up to the display's headroom. It is made again at another size.
    if (v->texture.id == 0 || v->textureExtent.x != render->extent.x || v->textureExtent.y != render->extent.y) {
        prGpuTextureRelease(v->device, v->texture);
        PrGpuTextureDesc texture = prGpuTextureDesc2d(PrGpuFormat_Rgba16F, render->extent,
            PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_Sampled);
        texture.name = "model view";
        if (prGpuTextureCreate(v->device, &texture, &v->texture) != PrStatus_Ok)
            v->texture = PrGpuTexture{};
        v->textureExtent = render->extent;
    }
    PrGpuGraphTexture shown = prGpuGraphImportTexture(render->graph, v->texture, PrGpuAccessFlag_ShaderRead);
    PrRenderDisplayOptions display = prRenderDisplayOptionsDefault();
    display.toneMap = v->toneMap;
    display.exposure =
        (v->toneMap == PrRenderToneMap_Neutral ? 1 : kAcesExposure) * prF32Exp2(v->lighting.compensation);
    display.headroom = render->headroom > 1 ? render->headroom : 1;
    prRenderDisplayAdd(r, render->graph, textures.color, shown, &display);
    prGpuGraphLeaveTexture(render->graph, shown, PrGpuAccessFlag_ShaderRead);
    v->progress = drawn;
    v->dirty = entering;
    ++v->renders;
    return PrStudioWindowGpuOutput{.texture = shown, .alpha = PrTextureAlpha_None};
}

void prModelViewFrame(PrModelView* view, PrLayoutNode parent) {
    PrKit* kit = view->kit;
    PrKitBoxStyle column{.place = {.width = prKitPercent(100), .height = prKitPercent(100), .flex = PrKitFlex_Fixed}};
    PrLayoutNode box = prKitBox(kit, parent, {}, column);
    // A model that is opened brings its description when its source arrives, which an update takes. The update writes
    // the view's scene before the window's frame begins.
    prModelViewUpdate(view, prUiCurrentRound(kit->ui)->time);
    PrModelProgress progress = view->model != nullptr ? prModelProgress(view->model) : PrModelProgress{};
    if (view->model == nullptr || progress.source != PrModelLoad_Ready) {
        PrKitTextStyle muted{.role = PrKitTextRole_BodySmall, .tone = PrKitTone_Muted};
        PrStringView why{};
        if (view->model != nullptr && progress.source == PrModelLoad_Failed)
            why = progress.sourceStatus == PrStatus_NotSupported ? "No format of the program reads the asset." :
                "The asset does not open as a model.";
        else if (view->model != nullptr)
            why = "Opening the asset.";
        prKitLabel(kit, box, {.text = why}, muted);
        if (view->model != nullptr && progress.source == PrModelLoad_Pending && view->gpuView != nullptr)
            prStudioWindowGpuViewInvalidate(view->gpuView);
        return;
    }
    buildBar(view, box);
    // The asset takes the room under the bar, which layout gives it, and renders at that size.
    PrKitPlace place{.width = prKitPercent(100), .flex = PrKitFlex_Fill};
    if (view->gpuView == nullptr)
        return;
    PrLayoutNode shown = prKitEmbed(kit, box, {.embed = prStudioWindowGpuViewEmbed(view->gpuView)}, place);
    PrUi* ui = kit->ui;
    prUiSetFlags(ui, shown, PrUiFlag_Pressable | PrUiFlag_Wheel);
    // A drag turns the orbit camera, and the wheel moves it nearer or farther. A press that is released before it moves
    // past kClickSlop is a click, which picks what shows under it and selects its node.
    view->clicked = false;
    PrUiDrag drag{};
    bool dragging = prUiDrag(ui, shown, 0, kClickSlop, &drag);
    if (dragging && drag.moved && (drag.delta.x != 0 || drag.delta.y != 0)) {
        view->camera = 0;
        view->input.drag = view->input.drag + drag.delta;
        view->dirty = true;
    }
    PrVec2 local{};
    if (dragging && drag.released && !drag.moved && !drag.cancelled && prUiLocalPoint(ui, shown, drag.origin, &local)) {
        // The click is on the asset as the last layout showed it, whose size the committed tree holds.
        PrVec2 extent = prLayoutVecToPx(prLayoutNodeContentExtent(kit->tree, shown));
        view->picked = pickAt(view, local, extent);
        view->clicked = true;
        prModelViewSetSelection(view, view->picked.node);
    }
    PrVec2 wheel{};
    if (prUiWheel(ui, shown, &wheel) && wheel.y != 0) {
        view->camera = 0;
        view->input.wheel += wheel.y / kWheelStep;
        view->dirty = true;
    }
    // A change, a part of the asset that loads, or the next moment of an animation renders the view again.
    bool adapting = view->stage != nullptr && prStageAdapting(view->stage);
    if (view->dirty || (view->playing && view->animation != kPrModelAnimationNone) || !prModelIsLoaded(view->model) ||
            !sameProgress(prModelProgress(view->model), view->progress) || adapting)
        prStudioWindowGpuViewInvalidate(view->gpuView);
}
