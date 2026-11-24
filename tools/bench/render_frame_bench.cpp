// What a frame of the model viewer costs on the GPU, pass by pass, which ./dev.sh bench render-frame runs.
//
// `render_frame_bench [options] <path>` composes a frame as the model viewer does, offscreen and without a window: the
// model at `path` in a stage (pr/stage.h), lit by its sky, its sun's shadow map and its probe volume, drawn by a frame
// renderer and tone mapped into a texture. It waits for the model to load and for the probe volume to converge, then
// times --frames frames, each submitted and waited for, with every pass of the graph timed on the GPU
// (PrGpuGraphTiming_Passes). It writes one line of JSON:
//
//   {"name": the case's name,
//    "extent": [width, height], in target pixels,
//    "lights": the lights of the frame's light set,
//    "textureBytes": the bytes of the texels of the model's textures (PrModelProgress::textureBytes),
//    "gpuMs": the median of the frames' times on the GPU, a command buffer each, "gpuMinMs" and "gpuMaxMs" their range,
//    "passes": [{"name": a pass's name, "ms": the mean time that the passes of that name ran in a frame, "spanMs": the
//        mean time from their starts to their ends, "count": the passes of that name in a frame}, ...], from the
//        most costly}
//
// and a table of the same to the standard error. The times of a pass are its span's (pr/gpu.h's PrGpuSpanTime): passes
// overlap on a GPU that defers its fragment work by tiles, so their spans add up to more than the frame.
//
// Options: --renderer forward|visibility|deferred (visibility), --area-shadows, --probes on|off, --no-sun, --camera N
// (the model's camera N, or the orbit camera that frames it), --extent WIDTHxHEIGHT (1920x1280, the model viewer's
// window of 960 by 640 at two pixels per px), --frames N (20), --name NAME, --png FILE (writes the last frame), --gpu
// NAME (a backend of lib/gpu).

#include "pr/array.h"
#include "pr/camera.h"
#include "pr/camera_orbit.h"
#include "pr/compress_select.h"
#include "pr/file.h"
#include "pr/float_convert.h"
#include "pr/format.h"
#include "pr/gpu.h"
#include "pr/gpu_graph.h"
#include "pr/gpu_select.h"
#include "pr/image.h"
#include "pr/image_select.h"
#include "pr/integer.h"
#include "pr/model.h"
#include "pr/model_select.h"
#include "pr/model_shaders.h"
#include "pr/print.h"
#include "pr/render.h"
#include "pr/render_content.h"
#include "pr/render_display.h"
#include "pr/render_forward.h"
#include "pr/render_frame.h"
#include "pr/render_gbuffer.h"
#include "pr/render_mesh_content.h"
#include "pr/render_scene.h"
#include "pr/render_view.h"
#include "pr/render_visbuffer.h"
#include "pr/sort.h"
#include "pr/stage.h"
#include "pr/string.h"
#include "pr/task.h"
#include "pr/texture.h"
#include "pr/texture_cache.h"
#include "pr/texture_select.h"
#include "pr/thread.h"

#include "tools/harness/harness.h"
#include "tools/harness/harness_gpu.h"

using namespace harness;
using namespace pr;

namespace {

// The frame renderers that draw the view.
enum {
    Renderer_Forward,
    Renderer_Visibility,
    Renderer_Deferred,
};
typedef uint8_t Renderer;

// The model viewer's orbit camera where a model starts, and the exposure at which it shows the ACES curve.
constexpr float kTurn = 0.25f;
constexpr float kTilt = 0.2f;
constexpr float kAcesExposure = 1.45f;

// The most frames drawn while the model loads and its probe volume converges.
constexpr uint32_t kSettleFrames = 3000;

// The frames drawn after the settling and before the timing, which let the traced shadows' histories fill.
constexpr uint32_t kWarmFrames = 64;

struct Options {
    Renderer renderer = Renderer_Visibility;
    bool areaShadows = false;
    bool probes = true;
    bool noSun = false;
    uint32_t camera = UINT32_MAX;
    PrUVec2 extent{1920, 1280};
    uint32_t frames = 20;
    PrStringView name{};
    PrStringView png{};
    PrGpuBackend backend = PrGpuBackend_Default;
    PrStringView path{};
};

struct Bench {
    Options o;
    PrTaskPool* pool = nullptr;
    PrCompressCodecSet* compress = nullptr;
    PrImageCodecSet* images = nullptr;
    PrModelFormatSet* formats = nullptr;
    PrTextureFormatSet* textureFormats = nullptr;
    PrGpuDevice* device = nullptr;
    PrTextureCache* textures = nullptr;
    PrRender* render = nullptr;
    PrRenderForward* forward = nullptr;
    PrRenderVisbuffer* PR_NULLABLE visbuffer = nullptr;
    PrRenderGbuffer* PR_NULLABLE gbuffer = nullptr;
    PrRenderView* view = nullptr;
    PrGpuGraph* graph = nullptr;
    PrGpuTexture shown{};

    PrModel* model = nullptr;
    PrModelPlacement* placement = nullptr;
    PrRenderScene scene{};
    PrRenderContent* content = nullptr;
    PrStage* stage = nullptr;
    PrCameraOrbit orbit{};
    bool fitted = false;        // the orbit has fitted the stage's sphere
    uint32_t lights = 0;        // the lights of the last frame's light set
};

// The colour that a frame's display pass reads, while the graph records.
struct Shown {
    Bench* bench;
    PrGpuGraphTexture color;
};

PrCamera cameraOf(Bench& b) {
    float aspect = float(b.o.extent.x) / float(b.o.extent.y);
    if (b.o.camera < prModelCameraCount(b.model))
        return prModelPlacementCamera(b.placement, b.o.camera, aspect);
    return prCameraOrbitCamera(&b.orbit, aspect);
}

// Adds the view's passes, as the model viewer's addView does, and returns the view's colour.
PrGpuGraphTexture addView(Bench& b) {
    PrCamera camera = cameraOf(b);
    PrRenderViewFrameDesc viewDesc = prRenderViewFrameDescDefault();
    viewDesc.camera = camera;
    viewDesc.extent = b.o.extent;
    const PrRenderViewFrame* viewFrame = prRenderViewFrame(b.view, b.graph, &viewDesc);
    PrRenderContentFrame* content = prRenderContentPrepare(b.content, b.graph, nullptr, 0);
    PrStageFrame lit{};
    prStageFrame(b.stage, b.graph, content, &lit);
    b.lights = prRenderSceneFrameLights(b.render, lit.lights).count;
    if (b.o.renderer == Renderer_Deferred && b.gbuffer != nullptr) {
        PrRenderGbufferViewDesc view = prRenderGbufferViewDescDefault();
        view.camera = camera;
        view.extent = b.o.extent;
        view.exposure = lit.exposure;
        view.frame = viewFrame;
        view.areaShadows = b.o.areaShadows;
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
        prRenderGbufferAdd(b.gbuffer, b.graph, &desc, &textures);
        return textures.color;
    }
    if (b.o.renderer == Renderer_Visibility && b.visbuffer != nullptr) {
        PrRenderVisbufferViewDesc view = prRenderVisbufferViewDescDefault();
        view.camera = camera;
        view.extent = b.o.extent;
        view.exposure = lit.exposure;
        view.frame = viewFrame;
        view.areaShadows = b.o.areaShadows;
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
        prRenderVisbufferAdd(b.visbuffer, b.graph, &desc, &textures);
        return textures.color;
    }
    PrRenderForwardViewDesc view = prRenderForwardViewDescDefault();
    view.camera = camera;
    view.extent = b.o.extent;
    view.exposure = lit.exposure;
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
    prRenderForwardAdd(b.forward, b.graph, &desc, &textures);
    return textures.color;
}

// Builds, records and submits a frame, tone mapped into the shown texture, and waits for its work. Returns the
// milliseconds that the device spent on it.
double frame(Bench& b, float delta) {
    prModelPlacementAdvance(b.placement, delta);
    prModelUpdate(b.model);
    prStageUpdate(b.stage, delta);
    PrSphere sphere{};
    if (!b.fitted && prStageSphere(b.stage, &sphere)) {
        b.fitted = true;
        prCameraOrbitFit(&b.orbit, sphere);
        b.orbit.distance = b.orbit.shownDistance = b.orbit.fitDistance;
    }
    prCameraOrbitAdvance(&b.orbit, nullptr, delta);
    prGpuGraphBegin(b.graph);
    prRenderFrameBegin(b.render);
    Shown* s = static_cast<Shown*>(prGpuGraphAlloc(b.graph, sizeof(Shown)));
    *s = Shown{&b, addView(b)};
    PrGpuGraphTexture shown = prGpuGraphImportTexture(b.graph, b.shown, PrGpuAccessFlag_ShaderRead);
    PrGpuGraphPassDesc passDesc{
        .name = "display",
        .viewCount = 1,
        .colorCount = 1,
        .color = {{.texture = shown, .load = PrGpuLoad_Discard, .store = PrGpuStore_Keep}},
    };
    PrGpuGraphPass display = prGpuGraphAddPass(b.graph, &passDesc, [](void* PR_NULLABLE context, PrGpuPass* pass) {
        const Shown& held = *static_cast<const Shown*>(context);
        PrRenderDisplayOptions shownAs = prRenderDisplayOptionsDefault();
        shownAs.exposure = kAcesExposure;
        prRenderDisplayDraw(held.bench->render, pass, prGpuGraphTexture(held.bench->graph, held.color), &shownAs);
    }, s);
    prGpuGraphUseTexture(b.graph, display, s->color, PrGpuAccessFlag_FragmentRead);
    prGpuGraphLeaveTexture(b.graph, shown, PrGpuAccessFlag_ShaderRead);
    PrGpuCommands* commands = nullptr;
    if (!prGpuCommandsBegin(b.device, nullptr, &commands))
        return 0;
    prGpuGraphRecord(b.graph, commands);
    return gpuSubmitAndWait(commands) * 1000;
}

// Returns true once the model has loaded and its probe volume, if the stage lights with one, has converged.
bool isSettled(Bench& b, uint32_t* loadedUpdates) {
    if (!prModelIsLoaded(b.model))
        return false;
    PrStageProbeInfo probes = prStageProbeInfo(b.stage);
    if (!probes.active)
        return true;
    if (*loadedUpdates == UINT32_MAX)
        *loadedUpdates = probes.volume.updates;
    return probes.convergence.converged && probes.convergence.updates > *loadedUpdates;
}

bool open(Bench& b) {
    PrGpuDeviceOptions deviceOptions = prGpuDeviceOptionsDefault();
    if (gpuDeviceCreate(b.o.backend, &deviceOptions, &b.device) != PrStatus_Ok) {
        printError("render_frame_bench: no GPU device\n");
        return false;
    }
    PrTextureCacheDesc cache = prTextureCacheDescDefault(b.device);
    cache.tasks = b.pool;
    b.textures = prTextureCacheCreate(&cache);
    PrRenderOptions options = prRenderOptionsDefault();
    options.textures = b.textures;
    options.tasks = b.pool;
    options.shaders = prModelShaderSet();
    if (b.o.probes || b.o.areaShadows)
        options.rayTracing = PrRenderRayTracing_Auto;
    if (prRenderCreate(b.device, &options, &b.render) != PrStatus_Ok ||
            prRenderForwardCreate(b.render, prModelForwardShaders(), &b.forward) != PrStatus_Ok)
        return false;
    if (b.o.renderer == Renderer_Visibility)
        prRenderVisbufferCreate(b.render, prModelVisbufferShaders(), &b.visbuffer);
    if (b.o.renderer == Renderer_Deferred)
        prRenderGbufferCreate(b.render, prModelGbufferShaders(), &b.gbuffer);
    b.view = prRenderViewCreate(b.render);
    b.graph = prGpuGraphCreate(b.device, nullptr);
    prGpuGraphSetTiming(b.graph, PrGpuGraphTiming_Passes);
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, b.o.extent,
        PrGpuTextureUsageFlag_RenderTarget | PrGpuTextureUsageFlag_Sampled);
    desc.name = "render_frame_bench shown";
    if (prGpuTextureCreate(b.device, &desc, &b.shown) != PrStatus_Ok)
        return false;

    PrModelOptions modelOptions = prModelOptionsDefault();
    modelOptions.textures = b.textureFormats;
    modelOptions.pool = b.pool;
    b.model = prModelOpenFile(b.o.path, b.formats, &modelOptions);
    prModelWait(b.model);
    if (prModelProgress(b.model).source != PrModelLoad_Ready) {
        printError("render_frame_bench: {} is not an asset that the model formats read\n", b.o.path);
        return false;
    }
    PrModelPlacementDesc placed = prModelPlacementDescDefault(PrRenderScene{});
    b.placement = prModelPlacementCreate(b.model, &placed);
    b.scene = prRenderSceneCreate(b.render);
    b.content = prRenderMeshContentCreate(b.render, b.scene);
    PrStageDesc stageDesc = prStageDescDefault();
    stageDesc.probeShaders = prModelProbeShaders();
    b.stage = prStageCreate(b.render, b.scene, &stageDesc);
    PrStageLighting lighting = prStageLighting(b.stage);
    lighting.probes = b.o.probes;
    lighting.environmentSun = !b.o.noSun;
    prStageSetLighting(b.stage, &lighting);
    prModelPopulate(b.model, b.render);
    prModelPlacementSetScene(b.placement, b.scene);
    prStageAdd(b.stage, b.placement);
    b.orbit = prCameraOrbitDefault();
    b.orbit.yaw = kTurn;
    b.orbit.pitch = kTilt;
    return true;
}

void close(Bench& b) {
    if (b.device != nullptr)
        prGpuDeviceWaitIdle(b.device);
    if (b.model != nullptr)
        prModelPopulate(b.model, nullptr);
    prModelPlacementDestroy(b.placement);
    prModelDestroy(b.model);
    prStageDestroy(b.stage);
    prRenderContentDestroy(b.content);
    if (b.render != nullptr && b.scene.id != 0)
        prRenderSceneDestroy(b.render, b.scene);
    prGpuGraphDestroy(b.graph);
    if (b.device != nullptr)
        prGpuTextureRelease(b.device, b.shown);
    prRenderViewDestroy(b.view);
    prRenderGbufferDestroy(b.gbuffer);
    prRenderVisbufferDestroy(b.visbuffer);
    prRenderForwardDestroy(b.forward);
    prRenderDestroy(b.render);
    // The cache frees its textures on the device before the device goes.
    if (b.textures != nullptr)
        prTextureCacheSetDevice(b.textures, b.device);
    prTextureCacheDestroy(b.textures);
    prGpuDeviceDestroy(b.device);
}

// The time of the passes of one name, added over the frames.
struct PassTotal {
    String name;
    double ms = 0;              // the time that the passes' work ran
    double spanMs = 0;          // the time from the start of each pass's work to its end
    uint32_t count = 0;         // the passes
};

// Adds the pass times of the graph's latest timed frame to `totals`, by name.
void addPassTimes(Bench& b, Array<PassTotal>& totals) {
    uint32_t count = prGpuGraphPassTimes(b.graph, nullptr, 0);
    Array<PrGpuGraphPassTime> times(count);
    prGpuGraphPassTimes(b.graph, times.begin(), count);
    for (const PrGpuGraphPassTime& time : times) {
        PassTotal* found = nullptr;
        for (PassTotal& total : totals) {
            if (total.name == time.name)
                found = &total;
        }
        if (found == nullptr) {
            totals.push(PassTotal{.name = time.name});
            found = &totals[totals.count() - 1];
        }
        found->ms += time.milliseconds;
        found->spanMs += time.spanMilliseconds;
        ++found->count;
    }
}

// Writes the shown texture as a PNG.
bool writePng(Bench& b, PrStringView path) {
    PrUVec2 extent = b.o.extent;
    Array<uint8_t> rgba(size_t(extent.x) * extent.y * 4);
    gpuTextureRead(b.device, b.shown, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0},
        PrPixels{rgba.begin(), size_t(extent.x) * 4, extent});
    PrPixelView pixels{rgba.begin(), size_t(extent.x) * 4, extent};
    size_t size = 0;
    prImageCodecSetEncode(b.images, "image/png", pixels, nullptr, 0, &size);
    Array<uint8_t> png(size);
    return prImageCodecSetEncode(b.images, "image/png", pixels, png.begin(), size, &size) == PrStatus_Ok &&
        prFileWrite(path, PrByteView{png.begin(), size});
}

int run(Bench& b) {
    if (!open(b))
        return 1;
    // A frame's delta is the model viewer's at 60 frames a second, so the stage's exposure and probes adapt alike.
    constexpr float kDelta = 1.0f / 60;
    uint32_t loadedUpdates = UINT32_MAX;
    uint32_t settle = 0;
    for (; settle < kSettleFrames && !isSettled(b, &loadedUpdates); ++settle) {
        frame(b, kDelta);
        // The loads run on the pool, and a frame that has nothing new to draw need not hurry them.
        if (!prModelIsLoaded(b.model))
            prThreadSleep(5);
    }
    if (settle == kSettleFrames)
        printError("render_frame_bench: the model did not settle in {} frames\n", kSettleFrames);
    for (uint32_t i = 0; i < kWarmFrames; ++i)
        frame(b, kDelta);
    Array<double> gpu;
    Array<PassTotal> totals;
    uint64_t timed = prGpuGraphTimedFrames(b.graph);
    uint32_t timedCount = 0;
    for (uint32_t i = 0; i < b.o.frames; ++i) {
        gpu.push(frame(b, kDelta));
        // The next frame's prGpuGraphBegin takes the times of this one, which the device's thread delivered.
        if (prGpuGraphTimedFrames(b.graph) != timed) {
            timed = prGpuGraphTimedFrames(b.graph);
            addPassTimes(b, totals);
            ++timedCount;
        }
    }
    if (b.o.png.size != 0 && !writePng(b, b.o.png))
        printError("render_frame_bench: could not write {}\n", b.o.png);
    sortItems(gpu.span(), [](double x, double y) { return x < y; });
    sortItems(totals.span(), [](const PassTotal& x, const PassTotal& y) { return x.ms > y.ms; });
    double median = gpu.count() != 0 ? gpu[gpu.count() / 2] : 0;
    PrModelProgress progress = prModelProgress(b.model);
    String line = format("{{\"name\": \"{}\", \"extent\": [{}, {}], \"lights\": {}, \"textureBytes\": {}, "
        "\"gpuMs\": {:.3f}, \"gpuMinMs\": {:.3f}, \"gpuMaxMs\": {:.3f}, \"passes\": [",
        b.o.name.size != 0 ? b.o.name : b.o.path, b.o.extent.x, b.o.extent.y, b.lights, progress.textureBytes, median,
        gpu.count() != 0 ? gpu[0] : 0.0, gpu.count() != 0 ? gpu[gpu.count() - 1] : 0.0);
    printError("render_frame_bench: {}: {} frames, gpu {:.2f} ms median ({:.2f} to {:.2f}), settled after {} frames, "
        "{} lights, {} MB of texels\n", b.o.name.size != 0 ? b.o.name : b.o.path, gpu.count(), median,
        gpu.count() != 0 ? gpu[0] : 0.0, gpu.count() != 0 ? gpu[gpu.count() - 1] : 0.0, settle, b.lights,
        progress.textureBytes >> 20);
    printError("  {:>8} {:>8} {:>5}  {}\n", "busy ms", "span ms", "count", "pass");
    for (uint32_t i = 0; i < totals.count(); ++i) {
        double ms = timedCount != 0 ? totals[i].ms / timedCount : 0;
        double span = timedCount != 0 ? totals[i].spanMs / timedCount : 0;
        uint32_t count = timedCount != 0 ? totals[i].count / timedCount : 0;
        line.append(format("{}{{\"name\": \"{}\", \"ms\": {:.3f}, \"spanMs\": {:.3f}, \"count\": {}}}",
            i != 0 ? ", " : "", totals[i].name, ms, span, count));
        printError("  {:>8.3f} {:>8.3f} {:>5}  {}\n", ms, span, count, totals[i].name);
    }
    line.append("]}");
    harnessWriteLine(line);
    close(b);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    Bench b;
    bool usage = false;
    for (int i = 1; i < argc && !usage; ++i) {
        PrStringView argument = argv[i];
        bool hasValue = i + 1 < argc;
        if (argument == "--renderer" && hasValue) {
            PrStringView name = argv[++i];
            if (name == "forward")
                b.o.renderer = Renderer_Forward;
            else if (name == "visibility")
                b.o.renderer = Renderer_Visibility;
            else if (name == "deferred")
                b.o.renderer = Renderer_Deferred;
            else
                usage = true;
        } else if (argument == "--area-shadows") {
            b.o.areaShadows = true;
        } else if (argument == "--probes" && hasValue) {
            PrStringView mode = argv[++i];
            usage = !(mode == "on" || mode == "off");
            b.o.probes = mode == "on";
        } else if (argument == "--no-sun") {
            b.o.noSun = true;
        } else if (argument == "--camera" && hasValue) {
            PrStringView number = argv[++i];
            uint64_t camera = 0;
            usage = !prU64Parse(number.data, number.size, &camera, 10) || camera >= UINT32_MAX;
            b.o.camera = uint32_t(camera);
        } else if (argument == "--frames" && hasValue) {
            PrStringView number = argv[++i];
            uint64_t frames = 0;
            usage = !prU64Parse(number.data, number.size, &frames, 10) || frames == 0 || frames > 10000;
            b.o.frames = uint32_t(frames);
        } else if (argument == "--extent" && hasValue) {
            PrStringView text = argv[++i];
            uint64_t width = 0;
            uint64_t height = 0;
            size_t x = 0;
            while (x < text.size && text.data[x] != 'x')
                ++x;
            usage = x == text.size || !prU64Parse(text.data, x, &width, 10) ||
                !prU64Parse(text.data + x + 1, text.size - x - 1, &height, 10) || width == 0 || height == 0 ||
                width > 16384 || height > 16384;
            b.o.extent = PrUVec2{uint32_t(width), uint32_t(height)};
        } else if (argument == "--name" && hasValue) {
            b.o.name = argv[++i];
        } else if (argument == "--png" && hasValue) {
            b.o.png = argv[++i];
        } else if (argument == "--gpu" && hasValue) {
            b.o.backend = PrGpuBackend(prBackendFromName(prGpuSelectInterface(), argv[++i]));
        } else if (b.o.path.size == 0) {
            b.o.path = argument;
        } else {
            usage = true;
        }
    }
    if (usage || b.o.path.size == 0) {
        printError("usage: render_frame_bench [--renderer forward|visibility|deferred] [--area-shadows] [--probes on|off] "
            "[--no-sun] [--camera N] [--extent WxH] [--frames N] [--name NAME] [--png FILE] [--gpu NAME] PATH\n");
        return 2;
    }
    b.pool = prTaskPoolCreate(PrTaskPoolBackend_Default, 7);
    b.compress = prCompressCodecSetCreateDefault();
    b.images = prImageCodecSetCreateDefault(b.compress);
    b.formats = prModelFormatSetCreateDefault(b.compress);
    b.textureFormats = prTextureFormatSetCreateDefault(b.compress, b.images, PrImageTextureColor_Stored);
    int status = run(b);
    prTextureFormatSetDestroy(b.textureFormats);
    prModelFormatSetDestroy(b.formats);
    prImageCodecSetDestroy(b.images);
    prCompressCodecSetDestroy(b.compress);
    prTaskPoolDestroy(b.pool);
    return status;
}
