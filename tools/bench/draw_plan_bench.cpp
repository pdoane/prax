// What lib/draw's planner costs to plan draw_features' features and workloads: each drawing is recorded into a picture
// as the draw benchmark records it, and planned for its target at the pixel ratio. A row's plan measure plans the
// picture anew in each frame (PrDrawPlanReferenceFlag_Replan), as a cold frame does; its steady measure prepares the
// same picture again, which reuses the frame's plan. The executor runs nothing, so the measures are the planner's and
// the renderer core's alone. The row also counts what the plan holds.
//
// Where the build has lib/draw's GPU executor and the platform has a GPU device, a row's gpu frames measure renders the
// picture with the GPU renderer as lib/draw's draw benchmark measures its frames: kSteadyFrames frames, each prepared
// and rendered in a command buffer of its own and submitted without waiting, per frame, with the device's mean time for
// one frame.
//
// The scenes rows measure steady frames of scenes built of every drawing's picture (Scenes): a grid in which one node's
// picture changes each frame, the drawings in a scroll container that scrolls by whole pixels, and the grid in a layer
// whose opacity an override animates. A row's plan measure plans the scene anew; its steady measure prepares each
// frame's play after the first few, which plans what the frame changes; its gpu frames measure renders the frames.
//
// `--images DIR` also renders each drawing's picture with the CPU renderer over the drawing's canvas, and writes it
// into DIR as a PNG named for the row. `--plans DIR` writes the plan that the GPU renderer's frames ran for each
// drawing into DIR (prDrawPlanDump), as a text file named for the row.

#include "pr/app_display.h"
#include "pr/draw.h"
#include "pr/draw_cpu.h"
#if defined(PR_DRAW_PLAN_BENCH_GPU)
#include "pr/draw_gpu.h"
#endif
#include "pr/draw_picture.h"
#include "pr/draw_plan.h"
#include "pr/draw_play.h"
#include "pr/draw_renderer.h"
#include "pr/draw_renderer_backend.h"
#include "pr/gpu.h"
#include "pr/gpu_memory.h"
#if defined(PR_DRAW_PLAN_BENCH_GPU)
#include "pr/gpu_select.h"
#endif
#include "pr/text_select.h"

#include "examples/draw_features/drawing.h"
#include "examples/draw_features/features.h"
#include "examples/draw_features/workloads.h"
#include "tools/harness/harness.h"
#include "tools/harness/harness_files.h"
#if defined(PR_DRAW_PLAN_BENCH_GPU)
#include "tools/harness/harness_gpu.h"
#endif
#include "tools/harness/harness_png.h"
#include "tools/harness/harness_resources.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace drawings;
using namespace harness;

namespace {

constexpr float kWidth = 1100;
constexpr float kHeight = 800;

// An executor that runs nothing.
PrDrawExecutorFrame* nullFrame(PrDrawExecutor*) {
    static PrDrawExecutorFrame frame{
        .destroyFn = [](PrDrawExecutorFrame*) {},
        .prepareFn = [](PrDrawExecutorFrame*, const PrDrawPlan*, const PrDrawTarget*) -> PrStatus {
            return PrStatus_Ok;
        },
        .renderFn = [](PrDrawExecutorFrame*, const PrDrawPlan*, PrGpuPass*, PrIVec2) {},
    };
    return &frame;
}

// Renders the picture over `canvas` with the CPU renderer, and writes it to `path`.
void writeImage(PrGpuDevice* device, const PrDrawPicture* picture, PrUVec2 extent, PrColor canvas, const std::string& path) {
    PrDrawExecutor* executor = nullptr;
    PrDrawRenderer* renderer = nullptr;
    if (prDrawCpuCreate(device, nullptr, &executor) != PrStatus_Ok ||
            prDrawRendererCreate(executor, nullptr, &renderer) != PrStatus_Ok)
        return;
    std::vector<uint8_t> bytes(size_t(extent.x) * extent.y * 4);
    for (size_t i = 0; i < bytes.size(); i += 4) {
        bytes[i] = uint8_t(canvas.r * 255 + 0.5f);
        bytes[i + 1] = uint8_t(canvas.g * 255 + 0.5f);
        bytes[i + 2] = uint8_t(canvas.b * 255 + 0.5f);
        bytes[i + 3] = 255;
    }
    PrPixels pixels{.data = bytes.data(), .stride = size_t(extent.x) * 4, .extent = extent};
    PrDrawPlay play{.picture = picture};
    if (prDrawRendererRenderPixels(renderer, &play, pixels, PrPixelFormat_Rgba8) == PrStatus_Ok)
        harnessWritePng(path.c_str(), PrPixelView{.data = bytes.data(), .stride = pixels.stride, .extent = extent});
    prDrawRendererDestroy(renderer);
}

#if defined(PR_DRAW_PLAN_BENCH_GPU)

// The frames of a gpu frames measure.
constexpr uint32_t kSteadyFrames = 32;

// A GPU renderer, its frame, and a texture that its frames render into.
struct GpuRender {
    PrGpuDevice* device = nullptr;
    PrDrawRenderer* renderer = nullptr;
    PrDrawFrame* frame = nullptr;
    PrGpuTexture texture{};

    GpuRender(PrUVec2 extent) {
        if (gpuDeviceCreate(PrGpuBackend_Default, nullptr, &device) != PrStatus_Ok)
            return;
        PrDrawExecutor* executor = nullptr;
        if (prDrawGpuCreate(device, nullptr, &executor) != PrStatus_Ok ||
                prDrawRendererCreate(executor, nullptr, &renderer) != PrStatus_Ok)
            return;
        frame = prDrawFrameCreate(renderer);
        PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, extent,
            PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
        prGpuTextureCreate(device, &desc, &texture);
    }

    ~GpuRender() {
        prDrawFrameDestroy(frame);
        prDrawRendererDestroy(renderer);
        if (device != nullptr) {
            prGpuTextureRelease(device, texture);
            prGpuDeviceDestroy(device);
        }
    }

    // Prepares and renders the play in kSteadyFrames frames, each in a command buffer of its own, and waits for the
    // last. Adds the device's time for the frames to `gpuSeconds`.
    void frames(const PrDrawPlay& play, PrUVec2 extent, PrColor clear, double* gpuSeconds) {
        frames([&]() -> const PrDrawPlay& { return play; }, extent, clear, gpuSeconds);
    }

    // As above, for the play that `next` returns for each frame.
    template <typename Next>
    void frames(Next next, PrUVec2 extent, PrColor clear, double* gpuSeconds) {
        PrGpuFence last = 0;
        for (uint32_t i = 0; i < kSteadyFrames; ++i) {
            PrGpuCommands* commands = nullptr;
            if (!prGpuCommandsBegin(device, nullptr, &commands))
                return;
            PrDrawTarget target{.extent = extent, .format = PrPixelFormat_Rgba8, .commands = commands};
            const PrDrawPlay& play = next();
            if (prDrawFramePrepare(frame, &play, &target) == PrStatus_Ok) {
                PrGpuSubresources all{};
                prGpuCommandsTextureBarrier(commands, texture, all, PrGpuAccessFlag_ShaderRead,
                    PrGpuAccessFlag_ColorAttachment);
                PrGpuPassDesc desc = prGpuPassDescColor(texture, PrGpuLoad_Clear, clear);
                PrGpuPass* pass = prGpuPassBegin(commands, &desc);
                prDrawFrameRender(frame, pass, PrIVec2{0, 0});
                prGpuPassEnd(pass);
                prGpuCommandsTextureBarrier(commands, texture, all, PrGpuAccessFlag_ColorAttachment,
                    PrGpuAccessFlag_ShaderRead);
            }
            prGpuCommandsOnDone(commands, [](void* PR_NULLABLE context, PrGpuOutcome, double seconds) {
                *static_cast<double*>(context) += seconds;
            }, gpuSeconds);
            last = prGpuCommandsSubmit(commands);
        }
        prGpuDeviceWait(device, last);
    }
};

#endif

// The plays of the steady measures, built of draw_features' pictures, each of which a frame plays in a state of its
// own: a grid of every drawing in which one picture changes from frame to frame; the drawings one below another in a
// scroll scope that scrolls by whole pixels; and the grid inside a keyed layer whose opacity a compositor animates.
struct Scenes {
    static constexpr uint64_t kLayer = 1;
    static constexpr uint64_t kScroll = 2;

    // The grid, the grid with its first drawing changed, the scroll, and the grid in the layer.
    const PrDrawPicture* pictures[4] = {};
    PrDrawValue value{};
    PrDrawPlay play{};

    ~Scenes() {
        for (const PrDrawPicture* picture : pictures)
            prDrawPictureRelease(picture);
    }

    // Records the pictures of the plays.
    void build(const std::vector<const PrDrawPicture*>& drawings, float width, float height) {
        PrDrawRecorder* recorder = prDrawRecorderCreate();
        // A grid of every drawing, an eighth of its size.
        const uint32_t columns = 8;
        for (uint32_t s = 0; s < 2; ++s) {
            prDrawRecorderBegin(recorder);
            for (uint32_t i = 0; i < drawings.size(); ++i) {
                PrDAffine2 place{
                    0.125, 0, 0, 0.125, double(i % columns) * double(width) / 8, double(i / columns) * double(height) / 8,
                };
                prDrawPushTransform(recorder, PrDrawTransform{.affine = place});
                prDrawEmbed(recorder, drawings[i == 0 && s == 1 ? 1 : i], PrDVec2{0, 0});
                prDrawPop(recorder);
            }
            pictures[s] = prDrawRecorderFinish(recorder);
        }
        // The drawings one below another, scrolled within the render.
        prDrawRecorderBegin(recorder);
        prDrawPushClip(recorder, PrDrawClip{.geometry = prDrawGeometryRect(PrRect{0, 0, width, height})});
        prDrawPushScroll(recorder, kScroll, PrRect{0, 0, 0, 700});
        for (uint32_t i = 0; i < drawings.size(); ++i)
            prDrawEmbed(recorder, drawings[i], PrDVec2{0, double(i) * double(height)});
        prDrawPop(recorder);
        prDrawPop(recorder);
        pictures[2] = prDrawRecorderFinish(recorder);
        // The grid under a layer that is a backdrop root, as a compositor's layer of animated opacity is.
        prDrawRecorderBegin(recorder);
        PrDrawLayer layer = prDrawLayerDefault();
        layer.key = kLayer;
        layer.backdropRoot = true;
        prDrawPushLayer(recorder, &layer);
        prDrawEmbed(recorder, pictures[0], PrDVec2{0, 0});
        prDrawPop(recorder);
        pictures[3] = prDrawRecorderFinish(recorder);
        prDrawRecorderDestroy(recorder);
    }

    // Returns the play of frame `frame` of a measure: 0 changes one picture, 1 scrolls, 2 animates the layer's opacity.
    const PrDrawPlay& at(uint32_t measure, uint32_t frame) {
        play = PrDrawPlay{.picture = pictures[measure == 0 ? frame % 2 : measure == 1 ? 2 : 3]};
        if (measure == 1) {
            // Down and back by 7 pixels a frame, within a viewport.
            uint32_t step = frame % 200;
            value = PrDrawValue{
                .key = kScroll,
                .flags = PrDrawValueFlag_Scroll,
                .scroll = {0, 7.0 * double(step < 100 ? step : 200 - step)},
            };
        } else if (measure == 2) {
            value = PrDrawValue{
                .key = kLayer,
                .flags = PrDrawValueFlag_Opacity,
                .opacity = 0.5f + 0.01f * float(frame % 40),
            };
        }
        play.values = measure != 0 ? &value : nullptr;
        play.valueCount = measure != 0 ? 1 : 0;
        return play;
    }
};

std::string rowName(const char* collection, uint32_t index, const char* name) {
    std::string row = std::string(collection) + " " + (index < 9 ? "0" : "") + std::to_string(index + 1) + " ";
    for (const char* c = name; *c != 0; ++c)
        row += *c == ' ' ? '-' : char(*c >= 'A' && *c <= 'Z' ? *c - 'A' + 'a' : *c);
    return row;
}

} // namespace

int main(int argc, char** argv) {
    setDrawingFiles(systemFiles(), programResources());
    float pixelRatio = 2;
    std::vector<const char*> names;
    const char* images = nullptr;
    const char* plans = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--images") == 0 && i + 1 < argc)
            images = argv[++i];
        else if (std::strcmp(argv[i], "--plans") == 0 && i + 1 < argc)
            plans = argv[++i];
        else
            names.push_back(argv[i]);
    }
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    static PrDrawExecutor executor{
        .name = "null",
        .capabilities = {.flags = PrDrawExecutorFlag_ReadsDestination, .maxSurfaceSide = 16384},
        .frameCreateFn = nullFrame,
    };
    executor.device = device;
    PrDrawRenderer* renderer = nullptr;
    prDrawRendererCreate(&executor, nullptr, &renderer);
    PrDrawFrame* frame = prDrawFrameCreate(renderer);
    PrTextShaper* shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrUVec2 extent{uint32_t(kWidth * pixelRatio), uint32_t(kHeight * pixelRatio)};
#if defined(PR_DRAW_PLAN_BENCH_GPU)
    GpuRender gpu(extent);
#endif
    std::printf("[");
    bool first = true;
    // The features, whose pictures the scenes are built of, then the workloads.
    struct Collection {
        const char* name;
        const Array<Drawing>& drawings;
    };
    const Collection collections[] = {{"features", allFeatures()}, {"workloads", workloadDrawings()}};
    std::vector<const PrDrawPicture*> pictures;
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    for (const Collection& collection : collections) {
        for (uint32_t d = 0; d < collection.drawings.count(); ++d) {
            const Drawing& drawing = collection.drawings[d];
            std::string row = rowName(collection.name, d, drawing.name);
            bool wanted = names.empty();
            for (const char* name : names)
                wanted = wanted || row.find(name) != std::string::npos;
            prDrawRecorderBegin(recorder);
            double ratio = double(pixelRatio);
            prDrawPushTransform(recorder, PrDrawTransform{.affine = PrDAffine2{ratio, 0, 0, ratio, 0, 0}});
            PrAppDisplay display = prAppDisplayDefault();
            display.pixelRatio = pixelRatio;
            drawDrawing(drawing, recorder, shaper, nullptr, display, nullptr, kWidth, kHeight, 0);
            prDrawPop(recorder);
            const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
        // Every feature is a picture of the scenes, which the rows that are not wanted measure no more of.
            pictures.push_back(picture);
            if (!wanted)
                continue;
            PrDrawPlay play{.picture = picture};
            if (images != nullptr)
                writeImage(device, picture, extent, drawingCanvas(drawing), std::string(images) + "/" + row + ".png");
            auto prepare = [&] {
                PrGpuCommands* commands = nullptr;
                prGpuCommandsBegin(device, nullptr, &commands);
                PrDrawTarget target{.extent = extent, .format = PrPixelFormat_Rgba8, .commands = commands};
                prDrawFramePrepare(frame, &play, &target);
                prGpuCommandsSubmit(commands);
            };
            prDrawRendererSetReference(renderer, PrDrawPlanReferenceFlag_Replan);
            HarnessCounters plan = harnessMeasure(prepare);
            PrDrawStats stats = prDrawFrameStats(frame);
            prDrawRendererSetReference(renderer, 0);
            HarnessCounters steady = harnessMeasure(prepare);
            harnessWriteCase(first, (row + " / plan").c_str(), plan);
            first = false;
            harnessWriteCase(false, (row + " / steady").c_str(), steady);
#if defined(PR_DRAW_PLAN_BENCH_GPU)
            if (gpu.frame != nullptr) {
                PrColor canvas = drawingCanvas(drawing);
            // The first frames compile pipelines and raise the device's clocks, so their time is not measured.
                double gpuSeconds = 0;
                gpu.frames(play, extent, canvas, &gpuSeconds);
                gpuSeconds = 0;
                uint32_t runs = 0;
                HarnessCounters frames = harnessMeasure([&] {
                    gpu.frames(play, extent, canvas, &gpuSeconds);
                    ++runs;
                });
                frames = harnessEach(frames, kSteadyFrames);
                frames.gpu = gpuSeconds * 1000 / (double(runs) * kSteadyFrames);
                harnessWriteCase(false, (row + " / gpu frames").c_str(), frames);
                const PrDrawPlan* rendered = prDrawFramePlan(gpu.frame);
                if (plans != nullptr && rendered != nullptr) {
                    PrRawString dump = prDrawPlanDump(rendered);
                    std::string path = std::string(plans) + "/" + row + ".txt";
                    if (FILE* file = std::fopen(path.c_str(), "w")) {
                        PrStringView text = prRawStringView(&dump);
                        std::fwrite(text.data, 1, text.size, file);
                        std::fclose(file);
                    }
                    prRawStringReset(&dump);
                }
                PrDrawStats g = prDrawFrameStats(gpu.frame);
                std::fprintf(stderr, "%-40s gpu frames %8.0f instr %7.1f us  gpu %6.1f us  device passes %u draws %u "
                    "primitives %u\n", row.c_str(), frames.instructions, frames.millis * 1000, frames.gpu * 1000,
                    g.devicePasses, g.deviceDraws, g.primitives);
            }
#endif
            std::fprintf(stderr, "%-40s plan %8.0f instr %7.1f us  steady %6.0f instr  draws %u passes %u surfaces %u "
                "culled %u atlas %u\n", row.c_str(), plan.instructions, plan.millis * 1000, steady.instructions,
                stats.plan.draws, stats.plan.passes, stats.plan.surfaces, stats.plan.culled, stats.atlasRasterized);
        }
    }
    // The steady measures of scenes: each plans its first frames, then measures each frame's prepare, which plans what
    // the frame changes.
    const char* sceneRows[3] = {"scenes 01 one-change", "scenes 02 scroll", "scenes 03 opacity"};
    Scenes scenes;
    scenes.build(std::vector<const PrDrawPicture*>(pictures.begin(), pictures.begin() + allFeatures().count()),
        kWidth * pixelRatio, kHeight * pixelRatio);
    for (uint32_t m = 0; m < 3; ++m) {
        std::string row = sceneRows[m];
        bool wanted = names.empty();
        for (const char* name : names)
            wanted = wanted || row.find(name) != std::string::npos;
        if (!wanted)
            continue;
        uint32_t index = 0;
        auto prepareAt = [&](uint32_t at) {
            PrGpuCommands* commands = nullptr;
            prGpuCommandsBegin(device, nullptr, &commands);
            PrDrawTarget target{.extent = extent, .format = PrPixelFormat_Rgba8, .commands = commands};
            prDrawFramePrepare(frame, &scenes.at(m, at), &target);
            prGpuCommandsSubmit(commands);
        };
        prDrawRendererSetReference(renderer, PrDrawPlanReferenceFlag_Replan);
        HarnessCounters plan = harnessMeasure([&] { prepareAt(0); });
        prDrawRendererSetReference(renderer, 0);
        for (uint32_t i = 0; i < 4; ++i)
            prepareAt(index++);
        HarnessCounters steady = harnessMeasure([&] { prepareAt(index++); });
        PrDrawStats stats = prDrawFrameStats(frame);
        harnessWriteCase(first, (row + " / plan").c_str(), plan);
        first = false;
        harnessWriteCase(false, (row + " / steady").c_str(), steady);
#if defined(PR_DRAW_PLAN_BENCH_GPU)
        if (gpu.frame != nullptr) {
            double gpuSeconds = 0;
            uint32_t at = 0;
            auto next = [&]() -> const PrDrawPlay& { return scenes.at(m, at++); };
            gpu.frames(next, extent, PrColor{1, 1, 1, 1}, &gpuSeconds);
            gpuSeconds = 0;
            uint32_t runs = 0;
            HarnessCounters frames = harnessMeasure([&] {
                gpu.frames(next, extent, PrColor{1, 1, 1, 1}, &gpuSeconds);
                ++runs;
            });
            frames = harnessEach(frames, kSteadyFrames);
            frames.gpu = gpuSeconds * 1000 / (double(runs) * kSteadyFrames);
            harnessWriteCase(false, (row + " / gpu frames").c_str(), frames);
            const PrDrawPlan* rendered = prDrawFramePlan(gpu.frame);
            if (plans != nullptr && rendered != nullptr) {
                PrRawString dump = prDrawPlanDump(rendered);
                std::string path = std::string(plans) + "/" + row + ".txt";
                if (FILE* file = std::fopen(path.c_str(), "w")) {
                    PrStringView text = prRawStringView(&dump);
                    std::fwrite(text.data, 1, text.size, file);
                    std::fclose(file);
                }
                prRawStringReset(&dump);
            }
            std::fprintf(stderr, "%-40s gpu frames %8.0f instr %7.1f us  gpu %6.1f us\n", row.c_str(),
                frames.instructions, frames.millis * 1000, frames.gpu * 1000);
        }
#endif
        std::fprintf(stderr, "%-40s plan %8.0f instr  steady %8.0f instr  draws %u passes %u surfaces %u kept %u\n",
            row.c_str(), plan.instructions, steady.instructions, stats.plan.draws, stats.plan.passes,
            stats.plan.surfaces, stats.plan.keptSurfaces);
    }
    for (const PrDrawPicture* picture : pictures)
        prDrawPictureRelease(picture);
    prDrawRecorderDestroy(recorder);
    std::printf("]\n");
    prTextShaperDestroy(shaper);
    prDrawFrameDestroy(frame);
    prDrawRendererDestroy(renderer);
    prGpuDeviceDestroy(device);
    releaseDrawings();
    return 0;
}
