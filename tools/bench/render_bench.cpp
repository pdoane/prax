// What lib/render's frames cost, which ./dev.sh bench render runs.
//
// `render_bench [--gpu NAME] <path>...` loads the asset at each path, of any format of the model host, as a model on a
// device with handles and on one with the slots alone, each with a renderer of its own, lights it with a clear sky and
// its sun, and draws it by each frame renderer that the device has. Each case writes a line of JSON:
//
//   {"name": the asset's name and the case,
//    "pipelines": the pipelines that the case's frame renderer made for its first frame,
//    "pipelineMs": the milliseconds that making them took,
//    "loadMs": the milliseconds from opening the asset to its model having every resource in the renderer, once for
//        each asset and tier, by the clock,
//    "textureBytes": the bytes of the texels of the renderer's textures that show the model's images, every level of
//        each (PrModelProgress::textureBytes),
//    "counts": {"time": the cost of one frame: building and recording its graph, and waiting for its work, with the
//        device's time}}
//
// A case's first frame makes the pipelines that it needs and no other frame does, so the frames that are measured make
// none. The asset is drawn by each case in a view of 1280 by 720 that frames its box. NAME is a backend of lib/gpu, the
// default one's by default.
//
// The asset's ray scene (pr/render_rays.h) is traced too, by the debug renderer (pr/render_trace.h): a ray through each
// pixel shaded with the sun's traced shadow, and four rays of occlusion from what each pixel's ray meets. Those rows
// hold "raysPerSecond": the rays that the frame traces at most, a pixel's ray and the rays from what it meets, over the
// device's time. A device with ray queries traces its acceleration structures, and is measured a third time as
// "software", tracing the scene in buffers that a device without them traverses.

#include "pr/array.h"
#include "pr/camera.h"
#include "pr/compress_select.h"
#include "pr/file.h"
#include "pr/float.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/gpu_select.h"
#include "pr/image_select.h"
#include "pr/model.h"
#include "pr/model_select.h"
#include "pr/render.h"
#include "pr/render_content.h"
#include "pr/render_display.h"
#include "pr/render_environment.h"
#include "pr/render_exposure.h"
#include "pr/render_forward.h"
#include "pr/render_gbuffer.h"
#include "pr/render_mesh_content.h"
#include "pr/render_rays.h"
#include "pr/render_scene.h"
#include "pr/render_trace.h"
#include "pr/render_visbuffer.h"
#include "pr/string.h"
#include "pr/texture.h"
#include "pr/texture_select.h"
#include "pr/time.h"

#include "tools/harness/harness.h"
#include "tools/harness/harness_gpu.h"

using namespace harness;
using namespace pr;

namespace {

constexpr PrUVec2 kExtent{1280, 720};
constexpr float kFov = 0.7f;

// The direction from the model toward the camera, and toward the light.
constexpr PrVec3 kToCamera{0.25f, 0.2f, 1};
constexpr PrVec3 kToLight{0.6f, 0.9f, 0.7f};

// A device with a renderer, its frame renderers and a graph on it. The visibility buffer and the deferred renderer are
// null on a device without bindless.
struct Target {
    PrGpuDevice* PR_NULLABLE device = nullptr;
    PrRender* PR_NULLABLE render = nullptr;
    PrRenderForward* PR_NULLABLE forward = nullptr;
    PrRenderVisbuffer* PR_NULLABLE visbuffer = nullptr;
    PrRenderGbuffer* PR_NULLABLE gbuffer = nullptr;
    PrRenderTrace* PR_NULLABLE trace = nullptr;
    PrGpuGraph* PR_NULLABLE graph = nullptr;
    PrGpuTexture shown{};       // what each frame shows its view in, which makes the view a result of the frame

    // The mesh contents of the scenes that the target drew, and their scenes' ids.
    Array<PrRenderContent*> contents;
    Array<uint32_t> contentScenes;
};

bool openTarget(Target* target, PrGpuBackend backend, bool slotsOnly, PrRenderRayTracing rayTracing) {
    PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
    options.slotsOnly = slotsOnly;
    if (gpuDeviceCreate(backend, &options, &target->device) != PrStatus_Ok)
        return false;
    PrRenderOptions renderOptions = prRenderOptionsDefault();
    renderOptions.rayTracing = rayTracing;
    if (prRenderCreate(target->device, &renderOptions, &target->render) != PrStatus_Ok)
        return false;
    prRenderTraceCreate(target->render, nullptr, &target->trace);
    if (prRenderForwardCreate(target->render, nullptr, &target->forward) != PrStatus_Ok)
        return false;
    // A device without bindless has no visibility buffer and no deferred renderer.
    prRenderVisbufferCreate(target->render, nullptr, &target->visbuffer);
    prRenderGbufferCreate(target->render, nullptr, &target->gbuffer);
    target->graph = prGpuGraphCreate(target->device, nullptr);
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, kExtent,
        PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_Sampled);
    desc.name = "render_bench shown";
    return prGpuTextureCreate(target->device, &desc, &target->shown) == PrStatus_Ok;
}

void closeTarget(Target* target) {
    if (target->device == nullptr)
        return;
    prGpuDeviceWaitIdle(target->device);
    prGpuGraphDestroy(target->graph);
    prGpuTextureRelease(target->device, target->shown);
    prRenderGbufferDestroy(target->gbuffer);
    prRenderVisbufferDestroy(target->visbuffer);
    prRenderTraceDestroy(target->trace);
    for (PrRenderContent* content : target->contents)
        prRenderContentDestroy(content);
    target->contents.clear();
    target->contentScenes.clear();
    prRenderForwardDestroy(target->forward);
    prRenderDestroy(target->render);
    prGpuDeviceDestroy(target->device);
}

// The frame renderers that draw a case.
enum {
    Technique_Forward,
    Technique_Visbuffer,
    Technique_Gbuffer,
};
typedef uint8_t Technique;

// A view of a scene: the forward renderer's view, which the visibility buffer and the deferred renderer draw at one
// sample per pixel.
struct View {
    PrRenderScene scene{};
    PrRenderForwardViewDesc desc{};
    Technique technique = Technique_Forward;
};

// Returns the mesh content of a scene of the target's renderer, which the first call for the scene's id creates and the
// target keeps.
PrRenderContent* meshContent(Target* target, PrRenderScene scene) {
    for (uint32_t i = 0; i < target->contentScenes.count(); ++i) {
        if (target->contentScenes[i] == scene.id)
            return target->contents[i];
    }
    target->contents.push(prRenderMeshContentCreate(target->render, scene));
    target->contentScenes.push(scene.id);
    return target->contents[target->contents.count() - 1];
}

// Adds a view's passes to the frame being built, and returns the view's color, or none for a scene that does not exist.
PrGpuGraphTexture addView(Target* target, const View& view) {
    // The scene's content in the frame, and what lights it.
    PrRenderContentFrame* content = prRenderContentPrepare(meshContent(target, view.scene), target->graph, nullptr, 0);
    if (view.technique == Technique_Gbuffer) {
        PrRenderGbufferViewDesc desc = prRenderGbufferViewDescDefault();
        desc.camera = view.desc.camera;
        desc.extent = view.desc.extent;
        desc.mask = view.desc.mask;
        desc.exposure = view.desc.exposure;
        desc.shadows = view.desc.shadows;
        PrRenderGbufferDesc frame = prRenderGbufferDescDefault();
        frame.contents = &content;
        frame.contentCount = 1;
        frame.lights = view.scene;
        frame.environment = prRenderSceneFrameEnvironment(target->render, view.scene);
        frame.time = prRenderSceneTime(target->render, view.scene);
        frame.views = &desc;
        frame.viewCount = 1;
        PrRenderGbufferViewTextures textures{};
        prRenderGbufferAdd(target->gbuffer, target->graph, &frame, &textures);
        return textures.color;
    }
    if (view.technique == Technique_Visbuffer) {
        PrRenderVisbufferViewDesc desc{
            .camera = view.desc.camera,
            .extent = view.desc.extent,
            .mask = view.desc.mask,
            .exposure = view.desc.exposure,
            .shadows = view.desc.shadows,
        };
        PrRenderVisbufferDesc frame = prRenderVisbufferDescDefault();
        frame.contents = &content;
        frame.contentCount = 1;
        frame.lights = view.scene;
        frame.environment = prRenderSceneFrameEnvironment(target->render, view.scene);
        frame.time = prRenderSceneTime(target->render, view.scene);
        frame.views = &desc;
        frame.viewCount = 1;
        PrRenderVisbufferViewTextures textures{};
        prRenderVisbufferAdd(target->visbuffer, target->graph, &frame, &textures);
        return textures.color;
    }
    PrRenderForwardDesc frame = prRenderForwardDescDefault();
    frame.contents = &content;
    frame.contentCount = 1;
    frame.lights = view.scene;
    frame.environment = prRenderSceneFrameEnvironment(target->render, view.scene);
    frame.time = prRenderSceneTime(target->render, view.scene);
    frame.views = &view.desc;
    frame.viewCount = 1;
    PrRenderForwardViewTextures textures{};
    prRenderForwardAdd(target->forward, target->graph, &frame, &textures);
    return textures.color;
}

// The pipelines that a technique's frame renderer has made, and the seconds that making them took.
struct Pipelines {
    uint32_t count;
    double seconds;
};

Pipelines pipelinesOf(const Target* target, Technique technique) {
    if (technique == Technique_Visbuffer) {
        PrRenderVisbufferPipelineInfo info = prRenderVisbufferPipelineInfo(target->visbuffer);
        return Pipelines{info.count, info.seconds};
    }
    if (technique == Technique_Gbuffer) {
        PrRenderGbufferPipelineInfo info = prRenderGbufferPipelineInfo(target->gbuffer);
        return Pipelines{info.count, info.seconds};
    }
    PrRenderForwardPipelineInfo info = prRenderForwardPipelineInfo(target->forward);
    return Pipelines{info.count, info.seconds};
}

// What the display pass of a frame reads while the graph records.
struct Shown {
    Target* target;
    PrGpuGraphTexture color;
};

// Builds, records and submits one frame of a view, shown in a texture of the frame, and waits for its work. Returns the
// milliseconds that the device spent on it.
double frame(Target* target, const View& view) {
    PrGpuGraph* graph = target->graph;
    prGpuGraphBegin(graph);
    prRenderFrameBegin(target->render);
    Shown* s = static_cast<Shown*>(prGpuGraphAlloc(graph, sizeof(Shown)));
    *s = Shown{target, addView(target, view)};
    PrGpuGraphTexture shown = prGpuGraphImportTexture(graph, target->shown, PrGpuAccessFlag_ShaderRead);
    PrGpuGraphPassDesc passDesc{
        .name = "display",
        .viewCount = 1,
        .colorCount = 1,
        .color = {{.texture = shown, .load = PrGpuLoad_Discard, .store = PrGpuStore_Keep}},
    };
    PrGpuGraphPass display = prGpuGraphAddPass(graph, &passDesc, [](void* PR_NULLABLE context, PrGpuPass* pass) {
        const Shown& s = *static_cast<const Shown*>(context);
        prRenderDisplayDraw(s.target->render, pass, prGpuGraphTexture(s.target->graph, s.color), nullptr);
    }, s);
    prGpuGraphUseTexture(graph, display, s->color, PrGpuAccessFlag_FragmentRead);
    // The shown texture is a result of the frame, so the graph records the passes that draw it.
    prGpuGraphLeaveTexture(graph, shown, PrGpuAccessFlag_ShaderRead);
    PrGpuCommands* commands = nullptr;
    if (!prGpuCommandsBegin(target->device, nullptr, &commands))
        return 0;
    prGpuGraphRecord(graph, commands);
    return gpuSubmitAndWait(commands) * 1000;
}

// Returns a camera that looks at the center of a box from the direction `toCamera`, from the least distance at which
// every corner of the box is in a view of kExtent, and a little further.
PrCamera framing(const PrBox3& box, PrVec3 toCamera) {
    PrVec3 center = (box.min + box.max) * 0.5f;
    PrVec3 back = prVec3Normalize(toCamera);
    PrVec3 right = prVec3Normalize(prVec3Cross(PrVec3{0, 1, 0}, back));
    PrVec3 up = prVec3Cross(back, right);
    float aspect = float(kExtent.x) / float(kExtent.y);
    float slope = prF32Tan(kFov * 0.5f);
    float distance = 1e-6f;
    float depth = 0;
    for (uint32_t corner = 0; corner < 8; ++corner) {
        PrVec3 offset = PrVec3{
            (corner & 1) != 0 ? box.max.x : box.min.x,
            (corner & 2) != 0 ? box.max.y : box.min.y,
            (corner & 4) != 0 ? box.max.z : box.min.z,
        } - center;
        float toward = prVec3Dot(offset, back);
        distance = prF32Max(distance, toward + prF32Abs(prVec3Dot(offset, up)) / slope);
        distance = prF32Max(distance, toward + prF32Abs(prVec3Dot(offset, right)) / (slope * aspect));
        depth = prF32Max(depth, toward);
    }
    distance *= 1.08f;
    return prCameraLookAt(center + back * distance, center, prCameraPerspective(kFov, aspect, (distance - depth) * 0.5f));
}

// Puts a populated model in a scene of a target lit by a clear sky and its sun, and returns the view that frames it.
View stage(Target* target, PrModel* model, PrModelPlacement* placement) {
    PrRenderScene scene = prRenderSceneCreate(target->render);
    PrRenderUpdate* update = prRenderUpdateBegin(target->render, scene);
    PrRenderSkyDesc sky = prRenderSkyDescDefault();
    sky.sunDirection = kToLight;
    PrRenderEnvironment environment = prRenderEnvironmentCreate(target->render);
    prRenderEnvironmentSetSky(target->render, environment, &sky);
    PrRenderSceneEnvironment lit = prRenderSceneEnvironmentDefault(environment);
    prRenderSceneEnvironmentSet(update, &lit);
    PrRenderLightDesc sun = prRenderLightDescDefault();
    sun.direction = -kToLight;
    sun.color = prRenderSkySunIrradiance(&sky);
    sun.castsShadows = true;
    prRenderLightAdd(update, &sun);
    prRenderUpdateCommit(update);
    prModelPlacementSetScene(placement, scene);
    prModelUpdate(model);
    PrBox3 box{};
    prModelPlacementBounds(placement, &box);
    PrVec3 light = prRenderSkySunIrradiance(&sky);
    float illuminance = 0.2126f * light.x + 0.7152f * light.y + 0.0722f * light.z;
    View view{.scene = scene, .desc = prRenderForwardViewDescDefault()};
    view.desc.camera = framing(box, kToCamera);
    view.desc.extent = kExtent;
    view.desc.exposure = prRenderExposureFromEv100(prRenderEv100FromIlluminance(illuminance));
    return view;
}

// What a case reports of its model's load: its time, and the bytes of its textures.
struct Load {
    double ms;
    uint64_t textureBytes;
};

// Draws the case's first frame, which makes its pipelines, and then measures its frames, and writes its row.
void measureCase(Target* target, View view, PrStringView name, Load load) {
    Pipelines before = pipelinesOf(target, view.technique);
    frame(target, view);
    Pipelines after = pipelinesOf(target, view.technique);
    double gpu = 0;
    HarnessCounters cost = harnessMeasure([&] {
        gpu = frame(target, view);
    });
    // harnessMeasure keeps the last batch, whose frames each took about the same time on the device.
    cost.gpu = gpu;
    HarnessCounts counts{};
    harnessCountsAdd(&counts, "time", cost);
    PrTextBuffer row{};
    harnessAppendFormat(&row, "{\"name\": \"%.*s\", \"pipelines\": %u, \"pipelineMs\": %.3f, \"loadMs\": %.3f, "
        "\"textureBytes\": %llu", int(name.size), name.data, after.count - before.count,
        (after.seconds - before.seconds) * 1000, load.ms, static_cast<unsigned long long>(load.textureBytes));
    harnessCountsWrite(&counts, &row);
    prTextBufferAppend(&row, "}");
    harnessWriteLine(prTextBufferView(&row));
    prTextBufferReset(&row);
}

// What a traced frame reads while the graph records it.
struct Traced {
    Target* target;
    PrGpuGraphTexture color;
};

// Builds, records and submits one frame of the debug renderer's view in `mode`, and waits for its work. Returns the
// milliseconds that the device spent on it.
double traceFrame(Target* target, PrRenderRayScene* rays, const View& view, PrRenderTraceMode mode,
        PrGpuTexture accumulation, uint32_t sample) {
    PrGpuGraph* graph = target->graph;
    prGpuGraphBegin(graph);
    prRenderFrameBegin(target->render);
    PrRenderContentFrame* content = prRenderContentPrepare(meshContent(target, view.scene), graph, nullptr, 0);
    PrRenderTraceViewDesc traced = prRenderTraceViewDescDefault();
    traced.camera = view.desc.camera;
    traced.extent = view.desc.extent;
    traced.exposure = view.desc.exposure;
    traced.mode = mode;
    traced.shadowLight = 0;
    traced.radius = 0.5f;
    traced.samples = 4;
    traced.sample = sample;
    PrGpuGraphTexture accumulated = prGpuGraphImportTexture(graph, accumulation, PrGpuAccessFlag_ShaderRead);
    prGpuGraphLeaveTexture(graph, accumulated, PrGpuAccessFlag_ShaderRead);
    traced.accumulation = accumulated;
    PrRenderTraceDesc desc = prRenderTraceDescDefault();
    desc.rays = prRenderRaySceneFrame(rays, graph, content);
    desc.lights = view.scene;
    desc.environment = prRenderSceneFrameEnvironment(target->render, view.scene);
    desc.time = prRenderSceneTime(target->render, view.scene);
    desc.views = &traced;
    desc.viewCount = 1;
    Traced* t = static_cast<Traced*>(prGpuGraphAlloc(graph, sizeof(Traced)));
    *t = Traced{target, {}};
    prRenderTraceAdd(target->trace, graph, &desc, &t->color);
    if (t->color.id == 0)
        return 0;
    PrGpuGraphTexture shown = prGpuGraphImportTexture(graph, target->shown, PrGpuAccessFlag_ShaderRead);
    PrGpuGraphPassDesc passDesc{
        .name = "display",
        .viewCount = 1,
        .colorCount = 1,
        .color = {{.texture = shown, .load = PrGpuLoad_Discard, .store = PrGpuStore_Keep}},
    };
    PrGpuGraphPass display = prGpuGraphAddPass(graph, &passDesc, [](void* PR_NULLABLE context, PrGpuPass* pass) {
        const Traced& s = *static_cast<const Traced*>(context);
        prRenderDisplayDraw(s.target->render, pass, prGpuGraphTexture(s.target->graph, s.color), nullptr);
    }, t);
    prGpuGraphUseTexture(graph, display, t->color, PrGpuAccessFlag_FragmentRead);
    prGpuGraphLeaveTexture(graph, shown, PrGpuAccessFlag_ShaderRead);
    PrGpuCommands* commands = nullptr;
    if (!prGpuCommandsBegin(target->device, nullptr, &commands))
        return 0;
    prGpuGraphRecord(graph, commands);
    return gpuSubmitAndWait(commands) * 1000;
}

// Measures the debug renderer's frames of an asset's ray scene, in Shade and in Occlusion, and writes their rows.
void measureRays(Target* target, const View& view, PrStringView asset, PrStringView tier) {
    PrRenderRayScene* rays = nullptr;
    if (target->trace == nullptr || prRenderRaySceneCreate(target->render, view.scene, &rays) != PrStatus_Ok)
        return;
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_R32F, kExtent,
        PrGpuTextureUsageFlag_Storage | PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture accumulation{};
    prGpuTextureCreate(target->device, &desc, &accumulation);
    const PrRenderTraceMode modes[] = {PrRenderTraceMode_Shade, PrRenderTraceMode_Occlusion};
    const PrStringView names[] = {"shade", "occlusion"};
    const uint32_t raysPerPixel[] = {2, 5};
    for (uint32_t m = 0; m < 2; ++m) {
        // The first frame builds the scene's structures and makes the pipelines.
        if (traceFrame(target, rays, view, modes[m], accumulation, 0) == 0)
            continue;
        double gpu = 0;
        uint32_t sample = 1;
        HarnessCounters cost = harnessMeasure([&] {
            gpu = traceFrame(target, rays, view, modes[m], accumulation, sample++);
        });
        cost.gpu = gpu;
        HarnessCounts counts{};
        harnessCountsAdd(&counts, "time", cost);
        PrRenderRaySceneInfo info = prRenderRaySceneInfo(rays);
        double traced = double(kExtent.x) * kExtent.y * raysPerPixel[m];
        PrTextBuffer row{};
        String named = format("{} rays {} {}", asset, names[m], tier);
        PrStringView name = named.view();
        harnessAppendFormat(&row, "{\"name\": \"%.*s\", \"raysPerSecond\": %.0f, \"triangles\": %u, "
            "\"instances\": %u", int(name.size), name.data, gpu > 0 ? traced / (gpu / 1000) : 0.0, info.triangles,
            info.instances);
        harnessCountsWrite(&counts, &row);
        prTextBufferAppend(&row, "}");
        harnessWriteLine(prTextBufferView(&row));
        prTextBufferReset(&row);
    }
    prGpuDeviceWaitIdle(target->device);
    prGpuTextureRelease(target->device, accumulation);
    prRenderRaySceneDestroy(rays);
}

// Adds `count` point lights about a box to a scene, each of a range of a tenth of the box's diagonal, and returns them.
Array<PrRenderLight> addLights(Target* target, PrRenderScene scene, const PrBox3& box, uint32_t count) {
    Array<PrRenderLight> lights;
    PrRenderUpdate* update = prRenderUpdateBegin(target->render, scene);
    PrVec3 size = box.max - box.min;
    float range = prVec3Length(size) * 0.1f;
    uint32_t state = 1;
    auto next = [&state]() {
        state = state * 1664525u + 1013904223u;
        return float(state >> 8) / float(1u << 24);
    };
    for (uint32_t i = 0; i < count; ++i) {
        PrRenderLightDesc light = prRenderLightDescDefault();
        light.kind = PrRenderLightKind_Point;
        light.position = box.min + PrVec3{size.x * next(), size.y * next(), size.z * next()};
        light.color = {next(), next(), next()};
        light.intensity = range * range * 100;
        light.range = range;
        lights.push(prRenderLightAdd(update, &light));
    }
    prRenderUpdateCommit(update);
    return lights;
}

void removeLights(Target* target, PrRenderScene scene, const Array<PrRenderLight>& lights) {
    PrRenderUpdate* update = prRenderUpdateBegin(target->render, scene);
    for (PrRenderLight light : lights)
        prRenderLightRemove(update, light);
    prRenderUpdateCommit(update);
}

// Measures each case of one asset on one target. Returns false if the asset does not read.
bool run(PrStringView path, Target* target, PrStringView tier, const PrModelFormatSet* formats, const PrModelOptions& options) {
    PrTimePerf start = prTimePerfNow();
    PrModel* model = prModelOpenFile(path, formats, &options);
    prModelWait(model);
    if (prModelProgress(model).source != PrModelLoad_Ready) {
        prModelDestroy(model);
        return false;
    }
    PrModelPlacementDesc placed = prModelPlacementDescDefault(PrRenderScene{});
    PrModelPlacement* placement = prModelPlacementCreate(model, &placed);
    prModelPopulate(model, target->render);
    prModelWait(model);
    Load load{prTimePerfMilliseconds(start, prTimePerfNow()), prModelProgress(model).textureBytes};
    View view = stage(target, model, placement);
    PrStringView asset = prFilePathName(path);
    view.technique = Technique_Forward;
    measureCase(target, view, format("{} forward {}", asset, tier), load);
    if (target->visbuffer != nullptr) {
        view.technique = Technique_Visbuffer;
        measureCase(target, view, format("{} visibility {}", asset, tier), load);
    }
    if (target->gbuffer != nullptr) {
        view.technique = Technique_Gbuffer;
        measureCase(target, view, format("{} deferred {}", asset, tier), load);
    }
    // The same frames with many point lights about the asset beside the sun, which each view bins into clusters, by
    // each technique that the device has.
    {
        PrBox3 box{};
        prModelPlacementBounds(placement, &box);
        const uint32_t counts[] = {256, 4096};
        for (uint32_t count : counts) {
            Array<PrRenderLight> lights = addLights(target, view.scene, box, count);
            const Technique techniques[] = {Technique_Forward, Technique_Visbuffer, Technique_Gbuffer};
            const PrStringView names[] = {"forward", "visibility", "deferred"};
            for (uint32_t t = 0; t < 3; ++t) {
                if ((techniques[t] == Technique_Visbuffer && target->visbuffer == nullptr) ||
                        (techniques[t] == Technique_Gbuffer && target->gbuffer == nullptr))
                    continue;
                view.technique = techniques[t];
                measureCase(target, view, format("{} {} lights {} {}", asset, count, names[t], tier), load);
            }
            removeLights(target, view.scene, lights);
        }
    }
    measureRays(target, view, asset, tier);
    prModelPlacementDestroy(placement);
    prRenderSceneDestroy(target->render, view.scene);
    prModelDestroy(model);
    return true;
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    PrImageCodecSet* images = prImageCodecSetCreateDefault(compress);
    PrModelFormatSet* formats = prModelFormatSetCreateDefault(compress);
    PrTextureFormatSet* textures = prTextureFormatSetCreateDefault(compress, images, PrImageTextureColor_Stored);
    PrModelOptions options = prModelOptionsDefault();
    options.textures = textures;
    int status = 0;
    PrGpuBackend backend = PrGpuBackend_Default;
    int first = 1;
    if (argc > 2 && PrStringView(argv[1]) == "--gpu") {
        backend = PrGpuBackend(prBackendFromName(prGpuSelectInterface(), argv[2]));
        first = 3;
    }
    // Each asset is drawn by a renderer of its own, whose first frames make every pipeline that the asset needs. The
    // third tier is a device with handles that traces rays in software.
    const bool tiers[] = {false, true, false};
    const PrStringView tierNames[] = {"handles", "slots", "software"};
    const PrRenderRayTracing tracing[] = {
        PrRenderRayTracing_Auto,
        PrRenderRayTracing_Auto,
        PrRenderRayTracing_Software,
    };
    for (uint32_t tier = 0; tier < 3; ++tier) {
        for (int i = first; i < argc; ++i) {
            Target target;
            bool drawn = openTarget(&target, backend, tiers[tier], tracing[tier]);
            bool rayQuery = drawn && (prGpuDeviceInfo(target.device).features & PrGpuFeatureFlag_RayQuery) != 0;
            // The third tier differs from the first only on a device with ray queries.
            if (tier < 2 || rayQuery)
                drawn = drawn && run(argv[i], &target, tierNames[tier], formats, options);
            closeTarget(&target);
            if (!drawn)
                status = 1;
        }
    }
    prTextureFormatSetDestroy(textures);
    prModelFormatSetDestroy(formats);
    prImageCodecSetDestroy(images);
    prCompressCodecSetDestroy(compress);
    return status;
}
