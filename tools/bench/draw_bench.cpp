// draw_bench: measures what recording and rendering each drawing costs, by renderer.
//
// ./dev.sh bench draw runs this and records its rows. A row is a drawing of a collection on one renderer, rendered at
// the collections' size times the pixel ratio, onto pixels in memory or, for a renderer that renders on a device, onto
// a texture of that size. A row reports what rendering cost the CPU, and for a device, the time that the device spent
// executing it. A render on a device waits for the device before the next render, so that what the engine does is the
// same from run to run. A frame prepared while the device works on another frame can find the resources it reuses busy,
// and would then make them anew. A row also reports what the render made (PrDrawStats). The drawing's first row also
// reports what recording it cost. Recording and rendering are measured by harnessMeasure, as the engine's other
// benchmarks measure theirs, after a render that warms the caches that a steady frame finds warm (fonts, glyph lists,
// textures).
//
// `draw_bench [--renderer NAME]... [--collection WORD]... [--pixel-ratio <pixels>] [--shaper NAME] [--slots] [--pack
// auto|never|always] [DRAWING]...` measures the named renderers, the collections whose names contain the words, and the
// drawings named by number or by a word of the name. --shaper names the shaper that shapes the text. --slots measures
// on a device of the slots tier. --pack says how the texture caches pack images. By default, draw_bench measures every
// feature drawing on the viewer's default renderer at a pixel ratio of 2, and shapes with the default shaper. The
// collections are the drawings of draw_features, its features, workloads and limits (examples/draw_features), and the
// vector artwork of draw_gallery's scenes (examples/draw_gallery).
//
// A renderer on a device renders each drawing twice, each in a row of its own: to 8 bits, and to half floats (`kHdr`),
// whose rows end in "hdr". A renderer in memory renders to 8 bits. A row on a device also has a draw measure and a
// frames measure. The draw measure prepares the frame and draws it in kDrawPasses passes of one command buffer. Its GPU
// time is that of one pass into the target, at the clocks of a steady stream of frames, and leaves out the passes into
// layers, which the frame's one preparation draws. The frames measure renders whole frames, each prepared and drawn in
// a command buffer of its own, one after another without waiting. Its GPU time is that of one frame, passes into layers
// included, at the clocks of a steady stream of frames. The render measure's GPU time is that of one frame on a device
// that idles between frames.
//
// `--images DIR` also writes what each row rendered into DIR, as a PNG named for the row. A half-float render is
// clamped to 8 bits.

#include "pr/app_display.h"
#include "pr/assert.h"
#include "pr/compress_select.h"
#include "pr/draw_commands.h"
#include "pr/float16.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/image_select.h"
#include "pr/text_select.h"
#include "pr/vec.h"

#include "examples/draw_features/drawing.h"
#include "examples/draw_features/features.h"
#include "examples/draw_features/limits.h"
#include "examples/draw_features/workloads.h"
#include "examples/draw_gallery/scenes.h"
#include "tools/harness/draw_renderers.h"
#include "tools/harness/harness.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/harness_gpu.h"
#include "tools/harness/harness_resources.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace drawings;
using namespace harness;
using namespace pr;

namespace {

// A collection of drawings, each drawn at the collections' size.
struct Collection {
    const char* name;
    const Array<Drawing>& (*drawings)();
};

// The most scenes of the gallery that its collection holds.
constexpr uint32_t kGalleryMaxScenes = 16;

// Draws the gallery's scene `index` as a drawing draws, with the drawing's shaper and cache, and with the pointer away
// from the scene, which then moves a pointer of its own.
template <uint32_t index>
void drawScene(PrDrawList* list, float width, float height, double time) {
    scenes::scenesOpen(drawingShaper(), drawingResources());
    scenes::scenesSetTextures(drawingTextures());
    uint32_t count = 0;
    const scenes::Scene* all = scenes::allScenes(&count);
    all[index].draw(list, width, height, time, scenes::SceneInput{});
}

// Returns the scenes of examples/draw_gallery as drawings, over their own backdrops.
const Array<Drawing>& galleryDrawings() {
    static const Array<Drawing> drawings = [] {
        constexpr void (*draws[kGalleryMaxScenes])(PrDrawList*, float, float, double) = {
            drawScene<0>, drawScene<1>, drawScene<2>, drawScene<3>, drawScene<4>, drawScene<5>, drawScene<6>,
            drawScene<7>, drawScene<8>, drawScene<9>, drawScene<10>, drawScene<11>, drawScene<12>, drawScene<13>,
            drawScene<14>, drawScene<15>,
        };
        uint32_t count = 0;
        const scenes::Scene* all = scenes::allScenes(&count);
        PR_ASSERT(count <= kGalleryMaxScenes && "the gallery's collection holds every scene");
        Array<Drawing> out;
        for (uint32_t i = 0; i < count && i < kGalleryMaxScenes; ++i)
            out.push(Drawing{all[i].name, all[i].description, draws[i], kInk});
        return out;
    }();
    return drawings;
}

// A frame of 4K video as a decoder gives it: a texture of 8-bit Y'CbCr 4:2:0 of BT.709 at studio range, on the bench's
// device, which main makes. The planes hold gradients, so that filtering them reads changing texels.
PrTexture* PR_NULLABLE gVideoFrame = nullptr;
constexpr PrUVec2 kVideoExtent{3840, 2160};

// Makes gVideoFrame on `device`. Leaves the frame without a texture on a device that holds no planar textures.
void makeVideoFrame(PrGpuDevice* PR_NULLABLE device) {
    const PrGpuTextureUsageFlags sampled = PrGpuTextureUsageFlag_Sampled;
    if (device == nullptr || !prGpuDeviceSupportsFormat(device, PrGpuFormat_Gbr8Biplanar420, sampled))
        return;
    PrUVec2 chromaExtent{kVideoExtent.x / 2, kVideoExtent.y / 2};
    Array<uint8_t> luma(size_t(kVideoExtent.x) * kVideoExtent.y);
    for (uint32_t y = 0; y < kVideoExtent.y; ++y) {
        for (uint32_t x = 0; x < kVideoExtent.x; ++x)
            luma[y * kVideoExtent.x + x] = uint8_t(16 + (x * 219) / kVideoExtent.x);
    }
    Array<uint8_t> chroma(size_t(chromaExtent.x) * chromaExtent.y * 2);
    for (uint32_t y = 0; y < chromaExtent.y; ++y) {
        for (uint32_t x = 0; x < chromaExtent.x; ++x) {
            uint8_t* c = chroma.data() + (y * chromaExtent.x + x) * 2;
            c[0] = uint8_t(16 + (x * 224) / chromaExtent.x);
            c[1] = uint8_t(16 + (y * 224) / chromaExtent.y);
        }
    }
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Gbr8Biplanar420, kVideoExtent, sampled);
    PrGpuTexture planes{};
    if (prGpuTextureCreate(device, &desc, &planes) != PrStatus_Ok)
        return;
    PrGpuTextureRegion lumaRegion = prGpuTextureRegion2d({0, 0}, kVideoExtent);
    prGpuTextureUpload(device, planes, &lumaRegion, luma.data(), kVideoExtent.x, 0);
    PrGpuTextureRegion chromaRegion = prGpuTextureRegion2d({0, 0}, chromaExtent);
    chromaRegion.plane = 1;
    prGpuTextureUpload(device, planes, &chromaRegion, chroma.data(), chromaExtent.x * 2, 0);
    PrTextureView frame = prTextureViewWhole(device, planes, PrTextureAlpha_None);
    frame.ycbcr = PrColorYcbcr{.bitDepth = 8, .siting = PrColorChromaSiting_Left, .subsamplingX = 1, .subsamplingY = 1};
    prColorYcbcrFromCicp(1, 1, false, &frame.ycbcr);
    // A frame of a video, which animates as the video plays.
    gVideoFrame = prTextureCreate(device, &frame, PrTextureFlag_Animates);
    prGpuTextureRelease(device, planes);
}

// Draws the video frame as examples/video draws it: fitted to the target, filtered, with rounded corners.
void drawVideoFrame(PrDrawList* list, float width, float height, double) {
    if (gVideoFrame == nullptr)
        return;
    float scale = prF32Min(width / float(kVideoExtent.x), height / float(kVideoExtent.y));
    float w = float(kVideoExtent.x) * scale;
    float h = float(kVideoExtent.y) * scale;
    PrRect placed{(width - w) / 2, (height - h) / 2, (width + w) / 2, (height + h) / 2};
    PrDrawSource source = prDrawSourceTexture(gVideoFrame, PrRect{0, 0, float(kVideoExtent.x), float(kVideoExtent.y)}, 0);
    PrDrawBrush brush = prDrawBrushImage(source, placed, PrDrawSampling_Linear);
    prDrawListCornerRect(list, prCornerRectRound(placed, 12), {.brush = &brush});
}

// A video frame, which measures what drawing a picture in planes of Y'CbCr costs (fragment against fragment-resolve).
const Array<Drawing>& videoDrawings() {
    static const Array<Drawing> drawings = [] {
        Array<Drawing> out;
        out.push(Drawing{"Video frame", "a 4K frame of Y'CbCr 4:2:0 fitted to the target", drawVideoFrame, kInk});
        return out;
    }();
    return drawings;
}

constexpr Collection kCollections[] = {
    {"Features", allFeatures}, {"Workloads", workloadDrawings}, {"Limits", limitDrawings},
    {"Gallery", galleryDrawings}, {"Video", videoDrawings},
};
constexpr float kWidth = 1100;
constexpr float kHeight = 800;

// Returns the name as a file name: lowercase letters and digits, with dashes between words.
std::string fileNameOf(const std::string& name) {
    std::string out = name;
    for (char& c : out)
        c = c >= 'A' && c <= 'Z'   ? char(c - 'A' + 'a') : c >= 'a' && c <= 'z' ? c : c >= '0' && c <= '9' ? c : '-';
    return out;
}

// Returns `count` premultiplied BGRA pixels of the color.
std::vector<uint8_t> pixelsOf(PrColor color, size_t count) {
    float a = std::clamp(color.a, 0.0f, 1.0f);
    auto byte = [](float v) { return uint8_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255)); };
    uint8_t pixel[4] = {byte(color.b * a), byte(color.g * a), byte(color.r * a), byte(a)};
    std::vector<uint8_t> pixels(count * 4);
    for (size_t i = 0; i < count; ++i)
        std::memcpy(pixels.data() + i * 4, pixel, 4);
    return pixels;
}

// What a render on a device draws into: the texture's format, named by a suffix of the row.
struct BenchOutput {
    const char* suffix;
    PrPixelFormat format;
};

// An 8-bit render, and one in half floats.
constexpr BenchOutput kSdr{"", PrPixelFormat_Bgra8};
constexpr BenchOutput kHdr{" hdr", PrPixelFormat_RgbaF16};

double nowMillis() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Times of one render, in milliseconds.
struct Times {
    double cpu = 0;             // until the work is submitted
    double gpu = 0;             // the device executing the work
};

// Returns the cost of one call of `run` (harnessMeasure), and the mean of the times that the measured calls report.
// harnessMeasure's first call warms the caches and is not measured.
template <typename Run>
HarnessCounters measure(Run run, Times* mean) {
    Times sum{};
    uint32_t calls = 0;
    HarnessCounters cost = harnessMeasure([&] {
        Times t = run();
        if (calls++ == 0)
            return;
        sum.cpu += t.cpu;
        sum.gpu += t.gpu;
    });
    uint32_t measured = calls > 1 ? calls - 1 : 1;
    *mean = Times{sum.cpu / measured, sum.gpu / measured};
    return cost;
}

bool matches(const std::vector<const char*>& words, const std::string& name) {
    if (words.empty())
        return true;
    for (const char* w : words)
        if (fileNameOf(name).find(fileNameOf(w)) != std::string::npos)
            return true;
    return false;
}

// Returns true if `which` names the drawing at `index`, by its number from one or by part of its name, as fileNameOf
// gives them, or if `which` is empty.
bool named(const Drawing& drawing, uint32_t index, const std::vector<const char*>& which) {
    if (which.empty())
        return true;
    for (const char* w : which) {
        char* end = nullptr;
        long number = std::strtol(w, &end, 10);
        bool numbered = end != w && *end == 0;
        if (numbered && number == long(index) + 1)
            return true;
        if (!numbered && fileNameOf(drawing.name).find(fileNameOf(w)) != std::string::npos)
            return true;
    }
    return false;
}

// Records the drawing into the list at the collections' size, at time zero, with its text shaped by `shaper` and its
// images realized in `textures`.
void record(PrDrawList* list, const Drawing& drawing, PrTextShaper* shaper, float pixelRatio, PrTextureCache* textures) {
    prDrawListClear(list);
    prDrawListPushTransformAffine2(list, PrAffine2{pixelRatio, 0, 0, pixelRatio, 0, 0});
    PrAppDisplay display = prAppDisplayDefault();
    display.pixelRatio = pixelRatio;
    drawDrawing(drawing, list, shaper, nullptr, display, textures, kWidth, kHeight, 0);
    prDrawListPopTransform(list);
}

// Where a render goes: pixels in memory, or a texture on the device, which rests in the accesses of shader reads.
struct BenchTarget {
    std::vector<uint8_t> pixels;
    uint32_t width;
    uint32_t height;
    PrGpuDevice* PR_NULLABLE device;
    PrGpuTexture texture;

    BenchOutput output;             // on a device: what the texture holds
};

// Renders the list over the background onto the target, and waits for completion. In memory, the host fills the pixels
// with the background first. On the device, the pass clears the texture to the background, and the texture lies beneath
// the list for backdrops. On a device, `frame` holds the render's frame, which it keeps for the next render with the
// same renderer.
Times render(PrDrawRenderer* renderer, PrDrawFrame* PR_NULLABLE& frame, BenchTarget& target, PrColor color,
        const std::vector<uint8_t>& background, const PrDrawList* list, PrStatus* status) {
    if (prDrawRendererDevice(renderer) != target.device) {
        target.pixels = background;
        PrPixels into{target.pixels.data(), size_t(target.width) * 4, {target.width, target.height}};
        double started = nowMillis();
        *status = prDrawRendererRenderPixels(renderer, list, into, PrPixelFormat_Bgra8);
        return Times{nowMillis() - started, 0};
    }
    double started = nowMillis();
    PrGpuCommands* commands = nullptr;
    if (!prGpuCommandsBegin(target.device, nullptr, &commands)) {
        *status = PrStatus_Lost;
        return Times{};
    }
    PrDrawBeneath beneath{};
    beneath.color = color;
    PrDrawTarget prepared{
        .extent = {target.width, target.height},
        .format = target.output.format,
        .commands = commands,
        .beneath = &beneath,
    };
    if (frame == nullptr)
        frame = prDrawFrameCreate(renderer);
    *status = prDrawFramePrepare(frame, list, &prepared);
    if (*status == PrStatus_Ok) {
        // The pass clears to the background: the color of its first pixel, which is premultiplied BGRA, reordered as
        // RGBA.
        PrGpuSubresources all{};
        prGpuCommandsTextureBarrier(commands, target.texture, all, PrGpuAccessFlag_ShaderRead,
            PrGpuAccessFlag_ColorAttachment);
        PrColor clear{
            float(background[2]) / 255, float(background[1]) / 255, float(background[0]) / 255,
            float(background[3]) / 255,
        };
        PrGpuPassDesc desc = prGpuPassDescColor(target.texture, PrGpuLoad_Clear, clear);
        PrGpuPass* pass = prGpuPassBegin(commands, &desc);
        prDrawFrameRender(frame, pass, PrIVec2{0, 0});
        prGpuPassEnd(pass);
        prGpuCommandsTextureBarrier(commands, target.texture, all, PrGpuAccessFlag_ColorAttachment,
            PrGpuAccessFlag_ShaderRead);
    }
    double submitted = nowMillis();
    double gpu = gpuSubmitAndWait(commands) * 1000;
    return Times{submitted - started, gpu};
}

// The number of passes in which a draw measure renders a prepared frame, one after another in one command buffer.
constexpr uint32_t kDrawPasses = 256;

// Prepares `list` in `frame`, which an earlier render created, and renders it kDrawPasses times in one command buffer.
// Each pass clears the target first. Waits for completion, and returns the time until submission and the device's time
// for one pass. The device runs the passes back to back, at the clocks of a steady stream of frames, so the time is
// steadier than that of one render. The frame's preparation is a small share of it.
Times drawPasses(PrDrawFrame* frame, BenchTarget& target, PrColor color, const std::vector<uint8_t>& background,
        const PrDrawList* list, PrStatus* status) {
    double started = nowMillis();
    PrGpuCommands* commands = nullptr;
    if (!prGpuCommandsBegin(target.device, nullptr, &commands)) {
        *status = PrStatus_Lost;
        return Times{};
    }
    PrDrawBeneath beneath{};
    beneath.color = color;
    PrDrawTarget prepared{
        .extent = {target.width, target.height},
        .format = target.output.format,
        .commands = commands,
        .beneath = &beneath,
    };
    *status = prDrawFramePrepare(frame, list, &prepared);
    if (*status == PrStatus_Ok) {
        PrGpuSubresources all{};
        prGpuCommandsTextureBarrier(commands, target.texture, all, PrGpuAccessFlag_ShaderRead,
            PrGpuAccessFlag_ColorAttachment);
        PrColor clear{
            float(background[2]) / 255, float(background[1]) / 255, float(background[0]) / 255,
            float(background[3]) / 255,
        };
        for (uint32_t i = 0; i < kDrawPasses; ++i) {
            PrGpuPassDesc desc = prGpuPassDescColor(target.texture, PrGpuLoad_Clear, clear);
            PrGpuPass* pass = prGpuPassBegin(commands, &desc);
            prDrawFrameRender(frame, pass, PrIVec2{0, 0});
            prGpuPassEnd(pass);
        }
        prGpuCommandsTextureBarrier(commands, target.texture, all, PrGpuAccessFlag_ColorAttachment,
            PrGpuAccessFlag_ShaderRead);
    }
    double submitted = nowMillis();
    double gpu = gpuSubmitAndWait(commands) * 1000;
    return Times{submitted - started, gpu / kDrawPasses};
}

// The number of frames that a steady measure renders one after another.
constexpr uint32_t kSteadyFrames = 32;

// Prepares and renders `list` in `frame`, which an earlier render created, kSteadyFrames times, each frame in a command
// buffer of its own that is submitted without waiting for the one before, and waits for the last. Returns the time
// until the last submission and the device's mean time for one frame: its passes into layers and its pass into the
// target, at the clocks of a steady stream of frames. A render measure's frame waits for the device before the next,
// which then starts at the clocks of an idle device.
Times steadyFrames(PrDrawFrame* frame, BenchTarget& target, PrColor color, const std::vector<uint8_t>& background,
        const PrDrawList* list, PrStatus* status) {
    double started = nowMillis();
    double spent = 0;
    PrGpuFence last = 0;
    PrColor clear{
        float(background[2]) / 255, float(background[1]) / 255, float(background[0]) / 255, float(background[3]) / 255,
    };
    for (uint32_t i = 0; i < kSteadyFrames; ++i) {
        PrGpuCommands* commands = nullptr;
        if (!prGpuCommandsBegin(target.device, nullptr, &commands)) {
            *status = PrStatus_Lost;
            return Times{};
        }
        PrDrawBeneath beneath{};
        beneath.color = color;
        PrDrawTarget prepared{
            .extent = {target.width, target.height},
            .format = target.output.format,
            .commands = commands,
            .beneath = &beneath,
        };
        *status = prDrawFramePrepare(frame, list, &prepared);
        if (*status == PrStatus_Ok) {
            PrGpuSubresources all{};
            prGpuCommandsTextureBarrier(commands, target.texture, all, PrGpuAccessFlag_ShaderRead,
                PrGpuAccessFlag_ColorAttachment);
            PrGpuPassDesc desc = prGpuPassDescColor(target.texture, PrGpuLoad_Clear, clear);
            PrGpuPass* pass = prGpuPassBegin(commands, &desc);
            prDrawFrameRender(frame, pass, PrIVec2{0, 0});
            prGpuPassEnd(pass);
            prGpuCommandsTextureBarrier(commands, target.texture, all, PrGpuAccessFlag_ColorAttachment,
                PrGpuAccessFlag_ShaderRead);
        }
        prGpuCommandsOnDone(commands, [](void* PR_NULLABLE context, PrGpuOutcome, double seconds) {
            *static_cast<double*>(context) += seconds;
        }, &spent);
        last = prGpuCommandsSubmit(commands);
    }
    double submitted = nowMillis();
    prGpuDeviceWait(target.device, last);
    return Times{(submitted - started) / kSteadyFrames, spent * 1000 / kSteadyFrames};
}

// Writes what a render left in the target as a PNG at `path`: its texture if the render was `onDevice`, and else its
// pixels in memory. The pixels are premultiplied, which a PNG reads as straight, so only an opaque render is exact.
void writeImage(PrImageCodecSet* codec, const BenchTarget& target, bool onDevice, const std::string& path) {
    size_t count = size_t(target.width) * target.height;
    std::vector<uint8_t> rgba(count * 4);
    if (!onDevice) {
        for (size_t i = 0; i < count; ++i) {
            const uint8_t* bgra = &target.pixels[i * 4];
            uint8_t* to = &rgba[i * 4];
            to[0] = bgra[2];
            to[1] = bgra[1];
            to[2] = bgra[0];
            to[3] = bgra[3];
        }
    } else {
        uint32_t bytes = prPixelFormatSize(target.output.format);
        std::vector<uint8_t> texels(count * bytes);
        gpuTextureRead(target.device, target.texture, PrGpuAccessFlag_ShaderRead, PrIVec2{0, 0},
            PrPixels{texels.data(), size_t(target.width) * bytes, {target.width, target.height}});
        for (size_t i = 0; i < count; ++i) {
            uint8_t* to = &rgba[i * 4];
            if (target.output.format == PrPixelFormat_Bgra8) {
                to[0] = texels[i * 4 + 2];
                to[1] = texels[i * 4 + 1];
                to[2] = texels[i * 4 + 0];
                to[3] = texels[i * 4 + 3];
                continue;
            }
            const PrFloat16* half = reinterpret_cast<const PrFloat16*>(&texels[i * 8]);
            for (int c = 0; c < 4; ++c) {
                float v = prFloat16ToFloat(half[c]);
                v = v < 0 ? 0 : v > 1 ? 1 : v;
                to[c] = uint8_t(v * 255 + 0.5f);
            }
        }
    }
    PrPixelView view{rgba.data(), size_t(target.width) * 4, {target.width, target.height}};
    size_t size = 0;
    prImageCodecSetEncode(codec, "image/png", view, nullptr, 0, &size);
    std::vector<uint8_t> png(size);
    if (prImageCodecSetEncode(codec, "image/png", view, png.data(), png.size(), &size) != PrStatus_Ok)
        return;
    FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr)
        return;
    std::fwrite(png.data(), 1, size, file);
    std::fclose(file);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    setDrawingFiles(systemFiles(), programResources());
    std::vector<const char*> configNames;
    std::vector<const char*> collectionNames;
    std::vector<const char*> drawings;
    float pixelRatio = 2;
    const char* images = nullptr;
    PrTextShaperBackend shaper = PrTextShaperBackend_Default;
    PrGpuDeviceOptions deviceOptions = prGpuDeviceOptionsDefault();
    PrTextureCachePack pack = PrTextureCachePack_Auto;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--renderer") == 0 && i + 1 < argc)
            configNames.push_back(argv[++i]);
        else if (std::strcmp(argv[i], "--collection") == 0 && i + 1 < argc)
            collectionNames.push_back(argv[++i]);
        else if (std::strcmp(argv[i], "--images") == 0 && i + 1 < argc)
            images = argv[++i];
        else if (std::strcmp(argv[i], "--slots") == 0)
            deviceOptions.withheldFeatures = PrGpuFeatureFlag_Bindless;
        else if (std::strcmp(argv[i], "--pack") == 0 && i + 1 < argc) {
            ++i;
            if (std::strcmp(argv[i], "never") == 0)
                pack = PrTextureCachePack_Never;
            else if (std::strcmp(argv[i], "always") == 0)
                pack = PrTextureCachePack_Always;
        } else if (std::strcmp(argv[i], "--pixel-ratio") == 0 && i + 1 < argc)
            pixelRatio = std::strtof(argv[++i], nullptr);
        else if (std::strcmp(argv[i], "--shaper") == 0 && i + 1 < argc &&
                prBackendIsBuilt(prTextShaperSelectInterface(), prBackendFromName(prTextShaperSelectInterface(), argv[i + 1])))
            shaper = PrTextShaperBackend(prBackendFromName(prTextShaperSelectInterface(), argv[++i]));
        else
            drawings.push_back(argv[i]);
    }
    if (collectionNames.empty())
        collectionNames.push_back("features");
    PrGpuDevice* device = nullptr;
    gpuDeviceCreate(PrGpuBackend_Default, &deviceOptions, &device);
    makeVideoFrame(device);
    std::vector<RendererConfig> configs = createConfigs(device, pack);
    if (configNames.empty() && !configs.empty())
        configNames.push_back(configs[defaultConfig(configs)].name);
    PrCompressCodecSet* compressCodec = images != nullptr ? prCompressCodecSetCreateDefault() : nullptr;
    PrImageCodecSet* imageCodec = compressCodec != nullptr ? prImageCodecSetCreateDefault(compressCodec) : nullptr;
    PrDrawList* list = prDrawListCreate();
    int status = 0;
    for (const Collection& collection : kCollections) {
        if (!matches(collectionNames, collection.name))
            continue;
        uint32_t width = uint32_t(kWidth * pixelRatio);
        uint32_t height = uint32_t(kHeight * pixelRatio);
        BenchTarget targets[] = {{{}, width, height, device, {}, kSdr}, {{}, width, height, device, {}, kHdr}};
        for (BenchTarget& target : targets) {
            PrGpuTextureDesc textureDesc = prGpuTextureDesc2d(
                prGpuFormatFromPixelFormat(target.output.format), PrUVec2{width, height},
                PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
            if (device != nullptr)
                prGpuTextureCreate(device, &textureDesc, &target.texture);
        }
        for (uint32_t d = 0; d < collection.drawings().count(); ++d) {
            const Drawing& drawing = collection.drawings()[d];
            if (!named(drawing, d, drawings))
                continue;
            std::string name = fileNameOf(collection.name) + " " + (d < 9 ? "0" : "") + std::to_string(d + 1) + " " +
                fileNameOf(drawing.name);
            // Each drawing sets its text with a shaper of its own.
            std::unique_ptr<PrTextShaper, decltype(&prTextShaperDestroy)> textShaper(prTextShaperCreate(shaper),
                prTextShaperDestroy);
            PrColor clear = drawingCanvas(drawing);
            std::vector<uint8_t> backgroundPixels = pixelsOf(clear, size_t(width) * height);
            // A list draws the textures of one device. The drawing is therefore recorded once for each cache that a
            // requested renderer draws from. The first recording is measured. An unmeasured recording precedes it and
            // realizes the drawing's images, so that neither the measured recording nor a render measures their
            // decoding. This matches a host whose images arrived before the frame.
            Times recordTimes{};
            HarnessCounters recorded{};
            PrTextureCache* recordedFor = nullptr;
            bool first = true;
            for (const RendererConfig& config : configs) {
                bool asked = false;
                for (const char* n : configNames)
                    asked = asked || std::strcmp(n, config.name) == 0;
                if (!asked)
                    continue;
                if (recordedFor == nullptr) {
                    record(list, drawing, textShaper.get(), pixelRatio, config.textures);
                    // An image's ask returns once its texture is ready, while the device may still be finishing the
                    // upload, which would count in the measure. The device settles first.
                    prGpuDeviceWaitIdle(prTextureCacheDevice(config.textures));
                    recorded = measure([&] {
                        double started = nowMillis();
                        record(list, drawing, textShaper.get(), pixelRatio, config.textures);
                        return Times{nowMillis() - started, 0};
                    }, &recordTimes);
                    recordedFor = config.textures;
                } else if (recordedFor != config.textures) {
                    record(list, drawing, textShaper.get(), pixelRatio, config.textures);
                    recordedFor = config.textures;
                }
                for (BenchTarget& target : targets) {
                    bool onDevice = prDrawRendererDevice(config.renderer) == target.device;
                    if (!onDevice && target.output.format != PrPixelFormat_Bgra8)
                        continue;
                    PrDrawFrame* frame = nullptr;
                    PrStatus rendered = PrStatus_Ok;
                    Times t{};
                    HarnessCounters rendering{};
                    bool ready = !(onDevice && target.texture.id == 0);
                    if (ready) {
                        rendering = measure([&] {
                            return render(config.renderer, frame, target, clear, backgroundPixels, list, &rendered);
                        }, &t);
                    }
                    if (!ready || rendered != PrStatus_Ok) {
                        std::fprintf(stderr, "draw_bench: %s failed on %s%s\n", name.c_str(), config.name,
                            target.output.suffix);
                        prDrawFrameDestroy(frame);
                        status = 1;
                        continue;
                    }
                    if (imageCodec != nullptr)
                        writeImage(imageCodec, target, onDevice,
                            std::string(images) + "/" + name + " - " + config.name + target.output.suffix + ".png");
                    double frameMillis = rendering.millis;
                    rendering.gpu = t.gpu;
                    HarnessCounts counts{};
                    harnessCountsAdd(&counts, "render", rendering);
                    if (onDevice) {
                        Times drawn{};
                        HarnessCounters drawCost = measure([&] {
                            return drawPasses(frame, target, clear, backgroundPixels, list, &rendered);
                        }, &drawn);
                        drawCost.gpu = drawn.gpu;
                        harnessCountsAdd(&counts, "draw", drawCost);
                        Times steady{};
                        HarnessCounters steadyCost = measure([&] {
                            return steadyFrames(frame, target, clear, backgroundPixels, list, &rendered);
                        }, &steady);
                        steadyCost = harnessEach(steadyCost, kSteadyFrames);
                        steadyCost.gpu = steady.gpu;
                        harnessCountsAdd(&counts, "frames", steadyCost);
                    }
                    PrDrawStats stats = frame != nullptr ? prDrawFrameStats(frame) : PrDrawStats{};
                    prDrawFrameDestroy(frame);
                    // Recording belongs to the drawing, whichever renderer renders it, so it goes on the first row.
                    char recording[48] = "";
                    if (first) {
                        std::snprintf(recording, sizeof(recording), ", \"record\": %.4f", recordTimes.cpu);
                        harnessCountsAdd(&counts, "record", recorded);
                    }
                    first = false;
                    char timing[96];
                    if (onDevice)
                        std::snprintf(timing, sizeof(timing), "\"cpu\": %.4f, \"gpu\": %.4f, \"render\": %.4f",
                            t.cpu, t.gpu, frameMillis);
                    else
                        std::snprintf(timing, sizeof(timing), "\"cpu\": %.4f, \"render\": %.4f", t.cpu, frameMillis);
                    PrTextBuffer row{};
                    harnessAppendFormat(&row,
                        "{\"name\": \"%s / %s%s\", \"commands\": %u%s, %s, \"passes\": %u, \"layer passes\": %u, "
                            "\"shared passes\": %u, \"list splits\": %u, \"layers\": %u, \"shared layers\": %u, "
                            "\"layer pixels\": %llu, \"draws\": %u, \"primitives\": %u, \"records\": %u, "
                            "\"paths\": %u, \"upload\": %llu",
                        name.c_str(), config.name, target.output.suffix, prDrawListCommandCount(list), recording,
                        timing, stats.passes, stats.layerPasses, stats.sharedPasses, stats.listSplits, stats.layers,
                        stats.sharedLayers,
                        static_cast<unsigned long long>(stats.layerPixels), stats.draws, stats.primitives,
                        stats.records, stats.pathFills, static_cast<unsigned long long>(stats.uploadBytes));
                    // The layers that each cause made and their pixels.
                    for (uint32_t c = 0; c < PrDrawLayerCause_Count; ++c) {
                        PrStringView cause = prDrawLayerCauseName(PrDrawLayerCause(c));
                        const PrDrawLayerStats& layers = stats.layerCauses[c];
                        harnessAppendFormat(&row, ", \"%.*s layers\": %u, \"%.*s layer pixels\": %llu",
                            int(cause.size), cause.data, layers.count, int(cause.size), cause.data,
                            static_cast<unsigned long long>(layers.pixels));
                    }
                    // The layers that the renderer keeps: those that the frame read and those that it drew, and the
                    // texels that the renderer then held.
                    harnessAppendFormat(&row,
                        ", \"kept layers\": %u, \"kept layer pixels\": %llu, \"kept layers drawn\": %u, \"kept texels\": %llu",
                        stats.keptLayers, static_cast<unsigned long long>(stats.keptLayerPixels),
                        stats.keptLayersDrawn, static_cast<unsigned long long>(stats.keptTexels));
                    // The bytes of the layer textures that the renderer keeps for its frames.
                    harnessAppendFormat(&row, ", \"layer bytes\": %llu",
                        static_cast<unsigned long long>(stats.layerBytes));
                    // Each pipeline's primitives, the target pixels that they cover, and its draws.
                    for (uint32_t p = 0; p < stats.pipelineCount; ++p) {
                        const PrDrawPipelineStats& pipeline = stats.pipelines[p];
                        int size = int(pipeline.name.size);
                        const char* pipelineName = pipeline.name.data;
                        harnessAppendFormat(&row, ", \"%.*s\": %u, \"%.*s pixels\": %llu, \"%.*s draws\": %u", size,
                            pipelineName, pipeline.primitives, size, pipelineName,
                            static_cast<unsigned long long>(pipeline.pixels), size, pipelineName, pipeline.draws);
                    }
                    harnessCountsWrite(&counts, &row);
                    prTextBufferAppend(&row, "}");
                    harnessWriteLine(prTextBufferView(&row));
                    prTextBufferReset(&row);
                    std::fflush(stdout);
                }
            }
            // The drawing's rows are written, so the caches may evict its images.
            trimConfigs();
        }
        for (BenchTarget& target : targets) {
            if (device != nullptr)
                prGpuTextureRelease(device, target.texture);
        }
    }
    prDrawListRelease(list);
    scenes::scenesClose();
    prImageCodecSetDestroy(imageCodec);
    prCompressCodecSetDestroy(compressCodec);
    destroyConfigs(configs);
    prTextureRelease(gVideoFrame);
    prGpuDeviceDestroy(device);
    releaseDrawings();
    return status;
}
