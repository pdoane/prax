// What creating the frame renderers' pipelines costs, which ./dev.sh bench render-pipelines runs.
//
// `render_pipelines_bench [--gpu NAME] [--set NAME] [--renderer NAME]` creates, on a device with handles, each pipeline
// that the forward, the visibility buffer and the deferred renderer can make for a shader set, and the compute
// pipelines that trace rays (rays): the debug renderer's, the probe volume's and the path tracer's. It times each
// creation. Once for every set, it times lib/render's own pipelines of traced shadows and of motion (shadows), which
// the renderer makes in the first frame that adds their passes. The sets are lib/model's (model) and
// examples/render_features' (features). Each pipeline writes a line of JSON:
//
//   {"name": the set, the renderer and the pipeline,
//    "ms": the milliseconds that creating the pipeline took,
//    "libraryBytes": the bytes of the library that holds the pipeline's shaders, for every backend}
//
// A pipeline's states are those that its renderer gives it. A system keeps the code that it compiled for a pipeline, so
// a run measures cold creations only for shaders that the system has not compiled before. NAME is a backend of lib/gpu,
// the default one's by default.

#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/model_shaders.h"
#include "pr/print.h"
#include "pr/render_forward.h"
#include "pr/render_gbuffer.h"
#include "pr/render_pathtrace.h"
#include "pr/render_probes.h"
#include "pr/render_ray_shadows.h"
#include "pr/render_rays.h"
#include "pr/render_shaders.h"
#include "pr/render_trace.h"
#include "pr/render_view.h"
#include "pr/render_visbuffer.h"
#include "pr/status.h"
#include "pr/string.h"
#include "pr/time.h"

#include "render_forward_shaders/RenderFeaturesForwardShaders.h"
#include "render_gbuffer_shaders/RenderFeaturesGbufferShaders.h"
#include "render_pathtrace_shaders/RenderFeaturesPathtraceShaders.h"
#include "render_shaders/RenderFeaturesProbeShaders.h"
#include "render_trace_shaders/RenderFeaturesTraceShaders.h"
#include "render_visbuffer_shaders/RenderFeaturesVisbufferShaders.h"
#include "tools/harness/harness.h"
#include "tools/harness/harness_gpu.h"

using namespace harness;
using namespace pr;

namespace {

// The formats that the renderers draw into.
constexpr PrGpuFormat kColorFormat = PrGpuFormat_Rgba16F;
constexpr PrGpuFormat kDepthFormat = PrGpuFormat_D32F;

// A set's passes for each renderer.
struct Set {
    PrStringView name;
    const PrRenderShaderSet* set;
    const PrRenderForwardShaders* forward;
    const PrRenderVisbufferShaders* visbuffer;
    const PrRenderGbufferShaders* gbuffer;
    const PrRenderTraceShaders* PR_NULLABLE trace;
    const PrRenderProbeShaders* probes;
    const PrRenderPathtraceShaders* pathtrace;
};

// What the measurement of one set and one renderer draws with.
struct Bench {
    PrGpuDevice* device;
    const Set* set;
    PrStringView renderer;
};

// Creates a library, or returns null if the device does not take it.
PrGpuShaderLibrary* PR_NULLABLE libraryOf(PrGpuDevice* device, PrByteView bytes) {
    PrGpuShaderLibrary* library = nullptr;
    PrStatus status = PrStatus_NotFound;
    if (bytes.size != 0)
        status = prGpuShaderLibraryCreate(device, bytes.data, bytes.size, &library);
    if (status != PrStatus_Ok) {
        printError("render_pipelines_bench: no library of {} bytes: {}\n", bytes.size, prStatusName(status));
        return nullptr;
    }
    return library;
}

// Creates the pipeline of `desc`, writes its row, and releases it.
void measure(const Bench& b, PrStringView pipeline, const PrGpuGraphicsPipelineDesc* PR_NULLABLE desc,
        PrByteView library, const PrGpuShaderLibrary* PR_NULLABLE compute = nullptr, PrStringView entry = {}) {
    PrGpuPipeline made{};
    PrTimePerf began = prTimePerfNow();
    if (desc != nullptr)
        prGpuPipelineCreateGraphics(b.device, desc, &made);
    else
        prGpuPipelineCreateCompute(b.device, compute, entry, pipeline, &made);
    double ms = prTimePerfMilliseconds(began, prTimePerfNow());
    String name = format("{} {} {}", b.set->name, b.renderer, pipeline);
    PrTextBuffer row{};
    harnessAppendFormat(&row, "{\"name\": \"%.*s\", \"ms\": %.3f, \"libraryBytes\": %zu, \"made\": %s}",
        int(name.view().size), name.view().data, ms, library.size, made.id != 0 ? "true" : "false");
    harnessWriteLine(prTextBufferView(&row));
    prTextBufferReset(&row);
    if (made.id != 0)
        prGpuPipelineRelease(b.device, made);
}

// Returns a pipeline's states for a draw with a depth test, as the renderers give them.
PrGpuGraphicsPipelineDesc drawDesc(PrGpuShaderLibrary* library, const PrRenderShaderSet* set, uint32_t geometry) {
    PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(library);
    if (geometry != kPrRenderNoLayout)
        prRenderGeometryVertexLayout(set, geometry, &desc.vertexLayout);
    desc.depthTest = true;
    desc.formats.depthStencil = kDepthFormat;
    desc.formats.samples = 1;
    desc.cull = PrGpuCull_Back;
    desc.depthCompare = PrGpuCompare_GreaterEqual;
    return desc;
}

// Calls `each(shader, geometry)` for each shader of the set, with the geometry that draws it.
template <typename Fn>
void forEachShader(const PrRenderShaderSet* set, Fn each) {
    for (uint32_t g = 0; g < set->geometryCount; ++g) {
        for (uint32_t v = 0; v < set->variantCount; ++v) {
            uint32_t shader = prRenderShaderSetShader(set, g, v);
            if (shader != kPrRenderNoShader && (set->geometries[g].kind == kPrRenderMesh ||
                    v == set->materialTypes[set->variants[v].type].firstVariant))
                each(shader, g);
        }
    }
}

// The name that a pipeline of a class of shading (PrRenderShadingClass) is measured under, after its pass's.
const char* const kShadingNames[PrRenderShadingClass_Count] = {"", " punctual"};

// Measures the masked depth of each geometry, and the surfaces of each class of shading and shader, of one renderer's
// libraries.
void measureDraws(const Bench& b, PrByteView depthBytes, const PrStringView* depthVertex,
        const PrStringView* depthFragment, PrByteView surfaceBytes, const PrStringView* surfaceVertex,
        const PrStringView* const* surfaceFragments, PrStringView surfaceName) {
    const PrRenderShaderSet* set = b.set->set;
    PrGpuShaderLibrary* depth = libraryOf(b.device, depthBytes);
    PrGpuShaderLibrary* surfaces = libraryOf(b.device, surfaceBytes);
    for (uint32_t g = 0; depth != nullptr && g < set->geometryCount; ++g) {
        PrGpuGraphicsPipelineDesc desc = drawDesc(depth, set, g);
        desc.vertex = depthVertex[g];
        desc.fragment = depthFragment[g];
        desc.depthWrite = true;
        measure(b, format("depth mask {}", g), &desc, depthBytes);
    }
    if (surfaces == nullptr)
        return;
    for (uint32_t c = 0; c < PrRenderShadingClass_Count; ++c) {
        const PrStringView* surfaceFragment = surfaceFragments[c];
        forEachShader(set, [&](uint32_t shader, uint32_t g) {
            if (surfaceFragment[shader].size == 0)
                return;
            PrGpuGraphicsPipelineDesc desc = drawDesc(surfaces, set, g);
            desc.vertex = surfaceVertex[g];
            desc.fragment = surfaceFragment[shader];
            desc.formats.colorCount = 1;
            desc.formats.color[0] = kColorFormat;
            desc.blend[0] = prGpuBlendPremultiplied();
            measure(b, format("{} {}{}", surfaceName, shader, kShadingNames[c]), &desc, surfaceBytes);
        });
    }
    prGpuShaderLibraryDestroy(surfaces);
    prGpuShaderLibraryDestroy(depth);
}

void measureForward(Bench b) {
    const PrRenderForwardShaders& p = *b.set->forward;
    measureDraws(b, p.depthMaskHandles, p.depthMaskVertex, p.depthMaskFragment, p.surfaceHandles, p.surfaceVertex,
        p.surfaceFragment, "surface");
}

void measureVisbuffer(Bench b) {
    const PrRenderVisbufferShaders& p = *b.set->visbuffer;
    const PrRenderShaderSet* set = b.set->set;
    measureDraws(b, p.depthMaskHandles, p.depthMaskVertex, p.depthMaskFragment, p.surfaceHandles, p.surfaceVertex,
        p.surfaceFragment, "blended");
    PrGpuShaderLibrary* visibility = libraryOf(b.device, p.visibilityHandles);
    if (visibility == nullptr)
        return;
    for (uint32_t k = 0; k < set->geometryKindCount; ++k) {
        if (p.visibilityVertex[k].size == 0)
            continue;
        for (uint32_t mask = 0; mask < 2; ++mask) {
            PrGpuGraphicsPipelineDesc desc = drawDesc(visibility, set, kPrRenderNoLayout);
            desc.vertex = p.visibilityVertex[k];
            desc.fragment = mask != 0 ? p.visibilityMaskFragment[k] : p.visibilityFragment[k];
            desc.depthWrite = true;
            desc.depthCompare = PrGpuCompare_Greater;
            desc.formats.colorCount = 1;
            desc.formats.color[0] = PrGpuFormat_Rg32Uint;
            measure(b, format("visibility {}{}", k, mask != 0 ? " mask" : ""), &desc, p.visibilityHandles);
        }
    }
    // The background, and then the shading of each class and shader, each over the pixels whose stencil holds it.
    for (uint32_t c = 0; c < PrRenderShadingClass_Count; ++c) {
        for (uint32_t i = c == 0 ? 0 : 1; i <= set->shaderCount; ++i) {
            if (i > 0 && p.shadeFragment[c][i - 1].size == 0)
                continue;
            PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(visibility);
            desc.vertex = "shadeVertex";
            desc.fragment = i == 0 ? PrStringView("shadeBackground") : p.shadeFragment[c][i - 1];
            desc.formats.colorCount = 1;
            desc.formats.color[0] = kColorFormat;
            desc.formats.depthStencil = PrGpuFormat_D32FS8;
            desc.stencilTest = true;
            desc.stencilReadMask = 0xff;
            desc.stencilFront = PrGpuStencilFace{.compare = PrGpuCompare_Equal};
            desc.stencilBack = desc.stencilFront;
            measure(b, i == 0 ? format("background") : format("shade {}{}", i - 1, kShadingNames[c]), &desc,
                p.visibilityHandles);
        }
    }
    // The motion of a view's pixels, which traced shadows follow.
    measure(b, "motion", nullptr, p.visibilityHandles, visibility, "visibilityMotion");
    prGpuShaderLibraryDestroy(visibility);
}

void measureGbuffer(Bench b) {
    const PrRenderGbufferShaders& p = *b.set->gbuffer;
    const PrRenderShaderSet* set = b.set->set;
    measureDraws(b, p.depthMaskHandles, p.depthMaskVertex, p.depthMaskFragment, p.surfaceHandles, p.surfaceVertex,
        p.surfaceFragment, "forward");
    PrGpuShaderLibrary* geometry = libraryOf(b.device, p.geometryHandles);
    if (geometry != nullptr) {
        forEachShader(set, [&](uint32_t shader, uint32_t g) {
            if (p.geometryFragment[shader].size == 0)
                return;
            PrGpuGraphicsPipelineDesc desc = drawDesc(geometry, set, g);
            desc.vertex = p.geometryVertex[g];
            desc.fragment = p.geometryFragment[shader];
            desc.depthWrite = true;
            desc.depthCompare = PrGpuCompare_Greater;
            desc.formats.colorCount = uint8_t(p.targetCount);
            for (uint32_t i = 0; i < p.targetCount; ++i)
                desc.formats.color[i] = p.targetFormats[i];
            measure(b, format("geometry {}", shader), &desc, p.geometryHandles);
        });
        prGpuShaderLibraryDestroy(geometry);
    }
    PrGpuShaderLibrary* light = libraryOf(b.device, p.lightHandles);
    if (light == nullptr)
        return;
    // The lighting's entry point of each class of shading (render_gbuffer_light.slang).
    const char* const lightFragments[PrRenderShadingClass_Count] = {"lightPixel", "lightPunctualPixel"};
    for (uint32_t c = 0; c < PrRenderShadingClass_Count; ++c) {
        PrGpuGraphicsPipelineDesc desc = prGpuGraphicsPipelineDescDefault(light);
        desc.vertex = "lightVertex";
        desc.fragment = lightFragments[c];
        desc.formats.colorCount = 1;
        desc.formats.color[0] = kColorFormat;
        measure(b, format("light{}", kShadingNames[c]), &desc, p.lightHandles);
    }
    prGpuShaderLibraryDestroy(light);
}

// Measures the compute pipelines that trace rays and shade what they meet: the debug renderer's, the probe volume's and
// the path tracer's, from their libraries for buffers and, on a device with ray queries, for its structures.
void measureRays(Bench b) {
    const Set& set = *b.set;
    bool rayQuery = (prGpuDeviceInfo(b.device).features & PrGpuFeatureFlag_RayQuery) != 0;
    struct Pass {
        PrStringView name;
        PrStringView entry;
        PrByteView handles;
        PrByteView rays;
    };
    Pass passes[3] = {
        {"probes", "probeTrace", set.probes->traceHandles, set.probes->traceRays},
        {"pathtrace", "pathtraceTrace", set.pathtrace->traceHandles, set.pathtrace->traceRays},
        {"trace", "traceShade", {}, {}},
    };
    if (set.trace != nullptr)
        passes[2] = Pass{"trace", "traceShade", set.trace->shadeHandles, set.trace->shadeRays};
    for (const Pass& pass : passes) {
        for (uint32_t hardware = 0; hardware < 2; ++hardware) {
            PrByteView bytes = hardware != 0 ? pass.rays : pass.handles;
            if (bytes.size == 0 || (hardware != 0 && !rayQuery))
                continue;
            PrGpuShaderLibrary* library = libraryOf(b.device, bytes);
            if (library == nullptr)
                continue;
            String name = format("{}{}", pass.name, hardware != 0 ? " ray queries" : "");
            measure(b, name, nullptr, bytes, library, pass.entry);
            prGpuShaderLibraryDestroy(library);
        }
    }
}

// Writes the row of a pipeline of lib/render's that a call made, timed by the call.
void shadowRow(PrStringView pipeline, double ms) {
    String name = format("render shadows {}", pipeline);
    PrTextBuffer row{};
    harnessAppendFormat(&row, "{\"name\": \"%.*s\", \"ms\": %.3f}", int(name.view().size), name.view().data, ms);
    harnessWriteLine(prTextBufferView(&row));
    prTextBufferReset(&row);
}

// Measures lib/render's pipelines of motion and of traced shadows, which its pass functions make when a frame first
// calls them: each call is timed. The passes are added to a frame that is never recorded.
void measureShadows(PrGpuDevice* device) {
    PrRenderOptions options = prRenderOptionsDefault();
    options.shaders = prModelShaderSet();
    PrRender* render = nullptr;
    if (prRenderCreate(device, &options, &render) != PrStatus_Ok)
        return;
    PrGpuGraph* graph = prGpuGraphCreate(device, nullptr);
    PrRenderView* view = prRenderViewCreate(render);
    prGpuGraphBegin(graph);
    prRenderFrameBegin(render);
    PrRenderViewFrameDesc frameDesc = prRenderViewFrameDescDefault();
    frameDesc.extent = PrUVec2{64, 64};
    const PrRenderViewFrame* frame = prRenderViewFrame(view, graph, &frameDesc);
    PrGpuTextureDesc depthDesc = prGpuTextureDesc2d(PrGpuFormat_D32F, frameDesc.extent,
        PrGpuTextureUsageFlag_DepthStencil | PrGpuTextureUsageFlag_Sampled);
    PrGpuGraphTexture depth = prGpuGraphAddTexture(graph, &depthDesc);
    PrTimePerf began = prTimePerfNow();
    PrGpuGraphTexture motion = prRenderViewFrameMotion(render, graph, frame, depth);
    shadowRow("motion", prTimePerfMilliseconds(began, prTimePerfNow()));
    PrRenderClusters clusters{};
    bool rayQuery = (prGpuDeviceInfo(device).features & PrGpuFeatureFlag_RayQuery) != 0;
    PrGpuGraphTexture samples{};
    for (uint32_t hardware = 0; hardware < (rayQuery ? 2u : 1u); ++hardware) {
        PrRenderRayFrame rays{};
        rays.hardware = hardware != 0;
        PrRenderRayShadowsTraceDesc trace{.rays = &rays, .view = frame, .clusters = &clusters, .depth = depth};
        began = prTimePerfNow();
        samples = prRenderRayShadowsTrace(render, graph, &trace);
        shadowRow(hardware != 0 ? "trace ray queries" : "trace", prTimePerfMilliseconds(began, prTimePerfNow()));
    }
    PrRenderRayShadowsDenoiseDesc denoise = prRenderRayShadowsDenoiseDescDefault();
    denoise.view = frame;
    denoise.depth = depth;
    denoise.motion = motion;
    denoise.samples = samples;
    began = prTimePerfNow();
    prRenderRayShadowsDenoise(render, graph, &denoise);
    shadowRow("denoise", prTimePerfMilliseconds(began, prTimePerfNow()));
    prGpuGraphBegin(graph);
    prRenderViewDestroy(view);
    prGpuGraphDestroy(graph);
    prRenderDestroy(render);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    PrGpuBackend backend = PrGpuBackend_Default;
    PrStringView onlySet{};
    PrStringView onlyRenderer{};
    for (int i = 1; i + 1 < argc; i += 2) {
        PrStringView option = argv[i];
        if (option == "--gpu")
            backend = PrGpuBackend(prBackendFromName(prGpuSelectInterface(), argv[i + 1]));
        else if (option == "--set")
            onlySet = argv[i + 1];
        else if (option == "--renderer")
            onlyRenderer = argv[i + 1];
    }
    const Set sets[] = {
        {
            "model", prModelShaderSet(), prModelForwardShaders(), prModelVisbufferShaders(), prModelGbufferShaders(),
            nullptr, prModelProbeShaders(), prModelPathtraceShaders(),
        },
        {
            "features", renderFeaturesForwardShaders()->set, renderFeaturesForwardShaders(),
            renderFeaturesVisbufferShaders(),
            renderFeaturesGbufferShaders(), renderFeaturesTraceShaders(), renderFeaturesProbeShaders(),
            renderFeaturesPathtraceShaders(),
        },
    };
    PrGpuDevice* device = nullptr;
    if (gpuDeviceCreate(backend, nullptr, &device) != PrStatus_Ok) {
        printError("render_pipelines_bench: no device\n");
        return 1;
    }
    if ((prGpuDeviceInfo(device).features & PrGpuFeatureFlag_Bindless) == 0) {
        printError("render_pipelines_bench: the device has no bindless\n");
        prGpuDeviceDestroy(device);
        return 1;
    }
    if (onlyRenderer.size == 0 || onlyRenderer == "shadows")
        measureShadows(device);
    for (const Set& set : sets) {
        if (onlySet.size != 0 && onlySet != set.name)
            continue;
        if (onlyRenderer.size == 0 || onlyRenderer == "forward")
            measureForward(Bench{device, &set, "forward"});
        if (onlyRenderer.size == 0 || onlyRenderer == "visibility")
            measureVisbuffer(Bench{device, &set, "visibility"});
        if (onlyRenderer.size == 0 || onlyRenderer == "deferred")
            measureGbuffer(Bench{device, &set, "deferred"});
        if (onlyRenderer.size == 0 || onlyRenderer == "rays")
            measureRays(Bench{device, &set, "rays"});
    }
    prGpuDeviceDestroy(device);
    return 0;
}
