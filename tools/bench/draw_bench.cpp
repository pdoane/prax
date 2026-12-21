// draw_bench: measures what recording and rendering each drawing costs, by renderer.
//
// ./dev.sh bench draw and draw-pages run this and record its rows. A row is a drawing of a collection on one renderer
// of lib/draw, rendered at the collections' size times the pixel ratio, onto pixels in memory or, for a renderer that
// renders on a device, onto a texture of that size. A row reports what rendering cost the CPU, and for a device, the
// time that the device spent executing it. A render on a device waits for the device before the next render, so that
// what the engine does is the same from run to run. A frame prepared while the device works on another frame can find
// the resources it reuses busy, and would then make them anew. A row also reports what the render made (PrDrawStats). A
// drawing is recorded into a picture of lib/draw, which each render plays. A page's scene is played into a play of
// lib/draw. The subject's first row also reports what recording it cost, and each row the bytes of a drawing's picture.
// Recording and rendering are measured by harnessMeasure, as the engine's other benchmarks measure theirs, after a
// render that warms the caches that a steady frame finds warm (fonts, glyph lists, textures). A device's draw, frames
// and scroll measures start once its frame draws with every pipeline that it asked for
// (PrDrawStats::compilingPipelines).
//
// `draw_bench [--renderer NAME]... [--collection WORD]... [--pixel-ratio <pixels>] [--shaper NAME] [--slots] [--repeat]
// [--pack auto|never|always] [--pipelines] [--page FILE]... [--images DIR] [--plans DIR] [DRAWING]...` measures the
// named renderers, the collections whose names contain the words, and the drawings named by number or by a word of the
// name. --shaper names the shaper that shapes the text. --slots measures on a device of the slots tier. --pack says how
// the texture caches pack images. By default, draw_bench measures every feature drawing on the viewer's default
// renderer at a pixel ratio of 2, and shapes with the default shaper. The collections are the drawings of
// draw_features, its features, workloads and limits (examples/draw_features), and the vector artwork of draw_gallery's
// scenes (examples/draw_gallery).
//
// --pipelines adds to each row the graphics pipelines that the device created since the row before, as `created`: what
// a cold device compiles for the first row of a run, as ./dev.sh bench webgpu-compile measures on WebGPU.
//
// --page adds a page that tools/pages/pages.py captured, by its HTML file beside its capture's JSON, to the Pages
// collection, which `--collection pages` measures. A page loads without its scripts, as the page-changes benchmark
// loads it, and is laid out in a viewport of kPageViewport at the pixel ratio. Its record measure plays its scene, and
// it renders at the viewport's size times the pixel ratio, over its canvas's color, as a browser's pass clears to it. A
// picture draws the textures of one device, so the page loads again for each cache that the renderers draw from.
//
// A renderer on a device renders each drawing twice, each in a row of its own: to 8 bits, and to half floats (`kHdr`),
// whose rows end in "hdr". A renderer in memory renders to 8 bits. A row on a device also has a draw measure and a
// frames measure. The draw measure prepares the frame and draws it in kDrawPasses passes of one command buffer. Its GPU
// time is that of one pass into the target, at the clocks of a steady stream of frames, and leaves out the passes into
// layers, which the frame's one preparation draws. The frames measure renders whole frames, each prepared and drawn in
// a command buffer of its own, one after another without waiting. Its GPU time is that of one frame, passes into layers
// included, at the clocks of a steady stream of frames. The render measure's GPU time is that of one frame on a device
// that idles between frames. A page's row on a device also has a scroll measure: frames as the frames measure renders
// them, each with every scroll container of the page moved on by kScrollStep, as a user's scroll moves them, so that it
// measures what planning a scroll costs.
//
// `--images DIR` also writes what each row rendered into DIR, as a PNG named for the row. A half-float render is
// clamped to 8 bits. `--write pdf|pdf-deflate|svg` measures writing each subject's play as a one-page document through
// lib/draw_writer in place of rendering it, with the renderer as the writer's rasterizer, which must keep its texels in
// memory (--renderer cpu), at one target pixel per pixel; pdf-deflate compresses the streams. Its rows report the
// document's bytes, and --images DIR then writes each document into DIR. `--repeat` renders the first drawing on the
// first renderer over and over (harnessRepeat), for a profiler to sample, as ./dev.sh profile draw_bench --repeat
// --renderer NAME DRAWING does. `--plans DIR` writes the plan that each row on a device drew for the subject's own play
// into DIR (prDrawPlanDump), as a text file named for the row.

#include "pr/app_display.h"
#include "pr/assert.h"
#include "pr/compress_select.h"
#include "pr/css_presentation.h"
#include "pr/draw_picture.h"
#include "pr/draw_renderer.h"
#include "pr/draw_writer_pdf.h"
#include "pr/draw_writer_svg.h"
#include "pr/float16.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/html_page.h"
#include "pr/image_select.h"
#include "pr/layout_scene.h"
#include "pr/task_select.h"
#include "pr/text_select.h"
#include "pr/thread.h"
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
#include "tools/shell/page_host.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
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
void drawScene(PrDrawRecorder* recorder, float width, float height, double time) {
    scenes::scenesOpen(drawingShaper(), drawingResources());
    scenes::scenesSetTextures(drawingTextures());
    uint32_t count = 0;
    const scenes::Scene* all = scenes::allScenes(&count);
    all[index].draw(recorder, width, height, time, scenes::SceneInput{});
}

// Returns the scenes of examples/draw_gallery as drawings, over their own backdrops.
const Array<Drawing>& galleryDrawings() {
    static const Array<Drawing> drawings = [] {
        constexpr void (*draws[kGalleryMaxScenes])(PrDrawRecorder*, float, float, double) = {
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
void drawVideoFrame(PrDrawRecorder* recorder, float width, float height, double) {
    if (gVideoFrame == nullptr)
        return;
    float scale = prF32Min(width / float(kVideoExtent.x), height / float(kVideoExtent.y));
    float w = float(kVideoExtent.x) * scale;
    float h = float(kVideoExtent.y) * scale;
    PrRect placed{(width - w) / 2, (height - h) / 2, (width + w) / 2, (height + h) / 2};
    PrDrawSource source = prDrawSourceTexture(gVideoFrame, PrRect{0, 0, float(kVideoExtent.x), float(kVideoExtent.y)}, 0);
    PrDrawBrush brush = prDrawBrushImage(source, placed, PrDrawSampling_Linear);
    prDrawShape(recorder, prDrawGeometryCornerRect(prCornerRectRound(placed, 12)), {.brush = &brush});
}

// A video frame, which measures what drawing a picture in planes of Y'CbCr costs.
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

// The viewport that a page is laid out in: the page-changes benchmark's, which is the size that a window starts with.
constexpr PrVec2 kPageViewport = {800, 600};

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

// Returns true if `which` names the item at `index` called `name`, by its number from one or by part of its name, as
// fileNameOf gives them, or if `which` is empty.
bool named(const char* name, uint32_t index, const std::vector<const char*>& which) {
    if (which.empty())
        return true;
    for (const char* w : which) {
        char* end = nullptr;
        long number = std::strtol(w, &end, 10);
        bool numbered = end != w && *end == 0;
        if (numbered && number == long(index) + 1)
            return true;
        if (!numbered && fileNameOf(name).find(fileNameOf(w)) != std::string::npos)
            return true;
    }
    return false;
}

// What a row records: a drawing, or a captured page.
class Subject {
public:
    virtual ~Subject() = default;

    // Readies the subject to record what draws images realized in `textures`. Returns false, saying why on stderr, if
    // it cannot.
    virtual bool ready(PrTextureCache* textures) = 0;

    // Records the subject in target pixels, at the pixel ratio, as `ready` last readied it.
    virtual void record() = 0;

    // Returns the play of what `record` last recorded, for `config`'s renderer.
    virtual PrDrawPlay play(const RendererConfig& config) = 0;

    // Returns the bytes of the picture that `record` last recorded, or zero for a play of a scene.
    virtual uint64_t bytes() const = 0;

    // The color that the target is cleared to before the play renders. A subject has it once it is ready.
    virtual PrColor canvas() const = 0;

    // Records the subject scrolled on by one more step (kScrollStep), as a user's scroll moves it from frame to frame,
    // and returns true; or returns false for a subject that does not scroll.
    virtual bool scroll() { return false; }
};

// A drawing, recorded at the collections' size, at time zero, with its text shaped by a shaper of its own.
class DrawingSubject : public Subject {
public:
    DrawingSubject(const Drawing& drawing, PrTextShaperBackend shaper, float pixelRatio) :
            drawing_(drawing), shaper_(prTextShaperCreate(shaper), prTextShaperDestroy), pixelRatio_(pixelRatio),
            recorder_(prDrawRecorderCreate(), prDrawRecorderDestroy) {}

    ~DrawingSubject() override { prDrawPictureRelease(picture_); }

    bool ready(PrTextureCache* textures) override {
        textures_ = textures;
        return true;
    }

    void record() override {
        PrDrawRecorder* recorder = recorder_.get();
        prDrawRecorderBegin(recorder);
        double ratio = double(pixelRatio_);
        prDrawPushTransform(recorder, PrDrawTransform{.affine = PrDAffine2{ratio, 0, 0, ratio, 0, 0}});
        PrAppDisplay display = prAppDisplayDefault();
        display.pixelRatio = pixelRatio_;
        drawDrawing(drawing_, recorder, shaper_.get(), nullptr, display, textures_, kWidth, kHeight, 0);
        prDrawPop(recorder);
        prDrawPictureRelease(picture_);
        picture_ = prDrawRecorderFinish(recorder);
    }

    PrDrawPlay play(const RendererConfig&) override { return PrDrawPlay{.picture = picture_}; }

    uint64_t bytes() const override { return picture_ != nullptr ? prDrawPictureBytes(picture_) : 0; }

    PrColor canvas() const override { return drawingCanvas(drawing_); }

private:
    const Drawing& drawing_;
    std::unique_ptr<PrTextShaper, decltype(&prTextShaperDestroy)> shaper_;
    float pixelRatio_;
    std::unique_ptr<PrDrawRecorder, decltype(&prDrawRecorderDestroy)> recorder_;
    const PrDrawPicture* PR_NULLABLE picture_ = nullptr;
    PrTextureCache* PR_NULLABLE textures_ = nullptr;
};

// How far a scroll measure moves a page's scroll containers in each frame, in px: whole target pixels at a pixel ratio
// of 2. After kScrollSteps steps it starts again from the top.
constexpr float kScrollStep = 4;
constexpr uint32_t kScrollSteps = 256;

// A captured page, loaded in `host` for each cache that it is readied for, and laid out and painted in kPageViewport.
// Recording plays the page's scene over its canvas, which the target is cleared to.
class PageSubject : public Subject {
public:
    PageSubject(page_host::PageHost& host, const std::string& page, float pixelRatio) :
            host_(host), page_(page), pixelRatio_(pixelRatio), player_(prLayoutPlayerCreate(), prLayoutPlayerDestroy) {}

    ~PageSubject() override { prLayoutSceneRelease(scene_); }

    bool ready(PrTextureCache* textures) override {
        if (scene_ != nullptr && textures == textures_)
            return true;
        prLayoutSceneRelease(scene_);
        scene_ = nullptr;
        textures_ = textures;
        // Each load starts from a host with no pages, whose images realize in `textures`.
        host_.reset();
        host_.setTextures(textures);
        std::string capture = std::filesystem::path(page_).replace_extension(".json").string();
        std::string url;
        if (!host_.addCapture(capture, &url, page_))
            return false;
        page_host::Page* page = host_.load(url, page_host::Capture_Wait);
        if (page == nullptr || host_.run() == page_host::RunEnd_Failed) {
            std::fprintf(stderr, "draw_bench: %s did not load\n", page_.c_str());
            return false;
        }
        PrAppDisplay display = prAppDisplayDefault();
        display.pixelRatio = pixelRatio_;
        PrDrawPlay painted{};
        bool rendered = host_.paint(page, page_host::Media_Screen, kPageViewport, display, host_.userPreferences(),
            prAffine2Identity(), player_.get(), &painted);
        PrHtmlPage* html = page_host::PageHost::htmlPage(page);
        PrCssPresentation* presentation = html != nullptr ? prHtmlPagePresentation(html) : nullptr;
        if (!rendered || presentation == nullptr) {
            std::fprintf(stderr, "draw_bench: %s has no rendering\n", page_.c_str());
            return false;
        }
        tree_ = prCssPresentationTree(presentation);
        scene_ = prLayoutTreeScene(tree_);
        return true;
    }

    void record() override {
        PrLayoutScenePlayOptions options = prLayoutScenePlayOptionsDefault();
        options.canvasFilled = true;
        options.transform = PrAffine2{pixelRatio_, 0, 0, pixelRatio_, 0, 0};
        play_ = prLayoutScenePlay(scene_, player_.get(), &options);
    }

    // Moves every scroll container of the scene, the viewport's included, on by kScrollStep from where the tree has it,
    // back to the start after kScrollSteps steps, and plays the scene there. The player clamps each to its range.
    bool scroll() override {
        uint32_t count = prLayoutSceneScrolls(tree_, scene_, nullptr, 0);
        scrolls_.resize(count);
        prLayoutSceneScrolls(tree_, scene_, scrolls_.data(), count);
        float by = kScrollStep * float(++scrolled_ % kScrollSteps);
        for (PrLayoutSceneScroll& s : scrolls_)
            s.offset.y += prLayoutScrollVecFromPx(PrDVec2{0, double(by)}).y;
        PrLayoutScenePlayOptions options = prLayoutScenePlayOptionsDefault();
        options.canvasFilled = true;
        options.transform = PrAffine2{pixelRatio_, 0, 0, pixelRatio_, 0, 0};
        options.scrolls = scrolls_.data();
        options.scrollCount = count;
        play_ = prLayoutScenePlay(scene_, player_.get(), &options);
        return true;
    }

    PrDrawPlay play(const RendererConfig&) override { return play_; }

    uint64_t bytes() const override { return 0; }

    PrColor canvas() const override { return prColorFromColor16(prLayoutSceneCanvasColor(scene_)); }

private:
    page_host::PageHost& host_;
    std::string page_;
    float pixelRatio_;
    std::unique_ptr<PrLayoutPlayer, decltype(&prLayoutPlayerDestroy)> player_;
    PrDrawPlay play_{};
    PrTextureCache* PR_NULLABLE textures_ = nullptr;
    PrLayoutTree* PR_NULLABLE tree_ = nullptr;
    const PrLayoutScene* PR_NULLABLE scene_ = nullptr;
    std::vector<PrLayoutSceneScroll> scrolls_;
    uint32_t scrolled_ = 0;
};

// Where a render goes: pixels in memory, or a texture on the device, which rests in the accesses of shader reads.
struct BenchTarget {
    std::vector<uint8_t> pixels;
    uint32_t width;
    uint32_t height;
    PrGpuDevice* PR_NULLABLE device;
    PrGpuTexture texture;

    BenchOutput output;             // on a device: what the texture holds
};

// Renders the subject over the background onto the target, and waits for completion. In memory, the host fills the
// pixels with the background first. On the device, the pass clears the texture to the background, and the texture lies
// beneath the picture for backdrops. On a device, `frame` holds the render's frame, which it keeps for the next render
// with the same renderer.
Times render(const RendererConfig& config, PrDrawFrame* PR_NULLABLE& frame, BenchTarget& target, PrColor color,
        const std::vector<uint8_t>& background, Subject& subject, PrStatus* status) {
    if (prDrawRendererDevice(config.renderer) != target.device) {
        target.pixels = background;
        PrPixels into{target.pixels.data(), size_t(target.width) * 4, {target.width, target.height}};
        double started = nowMillis();
        PrDrawPlay play = subject.play(config);
        *status = prDrawRendererRenderPixels(config.renderer, &play, into, PrPixelFormat_Bgra8);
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
        frame = prDrawFrameCreate(config.renderer);
    PrDrawPlay play = subject.play(config);
    *status = prDrawFramePrepare(frame, &play, &prepared);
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

// The most milliseconds that a device's frame renders again before its steady measures, until it draws with every
// pipeline that it asked for.
constexpr double kSettleMillis = 5000;

// The number of passes in which a draw measure renders a prepared frame, one after another in one command buffer.
constexpr uint32_t kDrawPasses = 256;

// Prepares the subject in `frame`, which an earlier render created, and renders it kDrawPasses times in one command
// buffer. Each pass clears the target first. Waits for completion, and returns the time until submission and the
// device's time for one pass. The device runs the passes back to back, at the clocks of a steady stream of frames, so
// the time is steadier than that of one render. The frame's preparation is a small share of it.
Times drawPasses(const RendererConfig& config, PrDrawFrame* frame, BenchTarget& target, PrColor color,
        const std::vector<uint8_t>& background, Subject& subject, PrStatus* status) {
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
    PrDrawPlay play = subject.play(config);
    *status = prDrawFramePrepare(frame, &play, &prepared);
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

// Prepares and renders the subject in `frame`, which an earlier render created, kSteadyFrames times, each frame in a
// command buffer of its own that is submitted without waiting for the one before, and waits for the last. Returns the
// time until the last submission and the device's mean time for one frame: its passes into layers and its pass into the
// target, at the clocks of a steady stream of frames. A render measure's frame waits for the device before the next,
// which then starts at the clocks of an idle device.
Times steadyFrames(const RendererConfig& config, PrDrawFrame* frame, BenchTarget& target, PrColor color,
        const std::vector<uint8_t>& background, Subject& subject, PrStatus* status, bool scrolls = false) {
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
        if (scrolls)
            subject.scroll();
        PrDrawPlay play = subject.play(config);
        *status = prDrawFramePrepare(frame, &play, &prepared);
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

// Writes the plan that the frame last drew into the file at `path`, if it has one.
void writePlan(const PrDrawFrame* PR_NULLABLE frame, const std::string& path) {
    const PrDrawPlan* plan = frame != nullptr ? prDrawFramePlan(frame) : nullptr;
    if (plan == nullptr)
        return;
    PrRawString dump = prDrawPlanDump(plan);
    if (FILE* file = std::fopen(path.c_str(), "w")) {
        PrStringView text = prRawStringView(&dump);
        std::fwrite(text.data, 1, text.size, file);
        std::fclose(file);
    }
    prRawStringReset(&dump);
}

// What the rows of a run share: the renderers and the names of those measured, and the codec that writes what each row
// rendered, with the directory that it writes into. The graphics pipelines that the device created since the last row
// (--pipelines), each a JSON object: its entry points, its specialization's words, its attachment's format as WebGPU
// names it, and whether it blends or reads its target.
std::vector<std::string> createdPipelines;

const char* webFormatOf(PrGpuFormat format) {
    switch (format) {
        case PrGpuFormat_R8:
        case PrGpuFormat_R8Alpha: return "r8unorm";
        case PrGpuFormat_R16F: return "r16float";
        case PrGpuFormat_R32F: return "r32float";
        case PrGpuFormat_Rgba16F: return "rgba16float";
        case PrGpuFormat_Bgra8: return "bgra8unorm";
        default: return "rgba8unorm";
    }
}

void pipelineCreated(void* PR_NULLABLE, const PrGpuGraphicsPipelineDesc* desc) {
    std::string words;
    for (uint32_t i = 0; i < desc->specialization.count; ++i)
        words += (i != 0 ? ", " : "") + std::to_string(desc->specialization.words[i]);
    char line[512];
    std::snprintf(line, sizeof(line),
        "{\"vertex\": \"%.*s\", \"fragment\": \"%.*s\", \"words\": [%s], \"format\": \"%s\", \"blend\": %s, \"reads\": %s}",
        int(desc->vertex.size), desc->vertex.data, int(desc->fragment.size), desc->fragment.data, words.c_str(),
        webFormatOf(desc->formats.color[0]), desc->blend[0].enabled ? "true" : "false", desc->readsTarget ? "true" : "false");
    createdPipelines.push_back(line);
}

struct Run {
    std::vector<RendererConfig> configs;
    std::vector<const char*> configNames;
    PrImageCodecSet* PR_NULLABLE imageCodec;
    const char* PR_NULLABLE images;
    const char* PR_NULLABLE plans;  // the directory that each row's plan is written into (--plans), or null
    bool repeat = false;            // the first render measured repeats for a profiler (harnessRepeat)
    int status = 0;

    // The format that each subject is written in instead of rendered (--write), or null, and the codecs of its writer.
    const char* PR_NULLABLE write;
    PrCompressCodecSet* PR_NULLABLE writeCompress;
    PrImageCodecSet* PR_NULLABLE writeImages;
};

// Writes the subject's play as a document of one page with `config`'s renderer as the writer's rasterizer, measures it
// as a row, and writes the document into the run's image directory if it has one.
void measureWrite(Run& run, const std::string& name, Subject& subject, const RendererConfig& config, uint32_t width,
        uint32_t height) {
    bool svg = std::strcmp(run.write, "svg") == 0;
    PrDrawWriterOptions options = prDrawWriterOptionsDefault();
    options.compress = std::strcmp(run.write, "pdf-deflate") == 0 ? run.writeCompress : nullptr;
    options.images = run.writeImages;
    options.rasterizer = config.renderer;
    options.rasterScale = 1;
    PrDrawWriter* writer = svg ? prDrawWriterSvgCreate(&options) : prDrawWriterPdfCreate(&options);
    std::string document;
    auto once = [&] {
        document.clear();
        double started = nowMillis();
        PrDrawWriterDocumentDesc desc{
            .write = [](void* PR_NULLABLE context, uint32_t, PrByteView bytes) {
                static_cast<std::string*>(context)->append(reinterpret_cast<const char*>(bytes.data), bytes.size);
            },
            .context = &document,
        };
        PrDrawWriterPage page{.play = subject.play(config), .extent = PrVec2{float(width), float(height)}};
        prDrawWriterWrite(writer, &desc, &page, 1);
        return Times{nowMillis() - started, 0};
    };
    Times t{};
    HarnessCounters cost = measure(once, &t);
    prDrawWriterDestroy(writer);
    if (run.images != nullptr) {
        std::string path = std::string(run.images) + "/" + name + (svg ? ".svg" : ".pdf");
        if (FILE* file = std::fopen(path.c_str(), "wb")) {
            std::fwrite(document.data(), 1, document.size(), file);
            std::fclose(file);
        }
    }
    HarnessCounts counts{};
    harnessCountsAdd(&counts, "write", cost);
    PrTextBuffer row{};
    harnessAppendFormat(&row, "{\"name\": \"%s / %s\", \"cpu\": %.4f, \"document bytes\": %llu", name.c_str(),
        run.write, t.cpu, static_cast<unsigned long long>(document.size()));
    harnessCountsWrite(&counts, &row);
    prTextBufferAppend(&row, "}");
    harnessWriteLine(prTextBufferView(&row));
    prTextBufferReset(&row);
    std::fflush(stdout);
}

// The targets that the rows of one size render into: 8 bits, and half floats on a device.
struct Targets {
    BenchTarget targets[2];

    Targets(PrGpuDevice* PR_NULLABLE device, uint32_t width, uint32_t height) :
            targets{{{}, width, height, device, {}, kSdr}, {{}, width, height, device, {}, kHdr}} {
        for (BenchTarget& target : targets) {
            PrGpuTextureDesc textureDesc = prGpuTextureDesc2d(prGpuFormatFromPixelFormat(target.output.format),
                PrUVec2{width, height}, PrGpuTextureUsageFlag_Sampled | PrGpuTextureUsageFlag_RenderTarget);
            if (device != nullptr)
                prGpuTextureCreate(device, &textureDesc, &target.texture);
        }
    }

    ~Targets() {
        for (BenchTarget& target : targets) {
            if (target.device != nullptr)
                prGpuTextureRelease(target.device, target.texture);
        }
    }

    Targets(const Targets&) = delete;
    Targets& operator=(const Targets&) = delete;
};

// Measures the subject on each renderer that the run names, into `targets`, and writes a row for each renderer and
// target, named `name`.
void measureSubject(Run& run, const std::string& name, Subject& subject, Targets& targets) {
    uint32_t width = targets.targets[0].width;
    uint32_t height = targets.targets[0].height;
    auto asked = [&](const RendererConfig& config) {
        for (const char* n : run.configNames)
            if (std::strcmp(n, config.name) == 0)
                return true;
        return false;
    };
    // The subject has its canvas once it is ready for the first renderer's cache.
    const RendererConfig* firstAsked = nullptr;
    for (const RendererConfig& config : run.configs) {
        if (firstAsked == nullptr && asked(config))
            firstAsked = &config;
    }
    if (firstAsked == nullptr)
        return;
    if (!subject.ready(firstAsked->textures)) {
        std::fprintf(stderr, "draw_bench: %s failed to load\n", name.c_str());
        run.status = 1;
        return;
    }
    PrColor clear = subject.canvas();
    std::vector<uint8_t> backgroundPixels = pixelsOf(clear, size_t(width) * height);
    // A picture draws the textures of one device. The subject is therefore recorded once for each cache that a
    // requested renderer draws from. The first recording is measured. An unmeasured recording precedes it and realizes
    // the subject's images, so that neither the measured recording nor a render measures their decoding. This matches a
    // host whose images arrived before the frame.
    Times recordTimes{};
    HarnessCounters recorded{};
    PrTextureCache* recordedFor = nullptr;
    bool first = true;
    for (const RendererConfig& config : run.configs) {
        if (!asked(config))
            continue;
        if (recordedFor != config.textures && !subject.ready(config.textures)) {
            std::fprintf(stderr, "draw_bench: %s failed to load for %s\n", name.c_str(), config.name);
            run.status = 1;
            continue;
        }
        if (recordedFor == nullptr) {
            subject.record();
            // An image's ask returns once its texture is ready, while the device may still be finishing the upload,
            // which would count in the measure. The device settles first.
            prGpuDeviceWaitIdle(prTextureCacheDevice(config.textures));
            recorded = measure([&] {
                double started = nowMillis();
                subject.record();
                return Times{nowMillis() - started, 0};
            }, &recordTimes);
            recordedFor = config.textures;
        } else if (recordedFor != config.textures) {
            subject.record();
            recordedFor = config.textures;
        }
        if (run.write != nullptr) {
            measureWrite(run, name, subject, config, width, height);
            continue;
        }
        for (BenchTarget& target : targets.targets) {
            bool onDevice = prDrawRendererDevice(config.renderer) == target.device;
            if (!onDevice && target.output.format != PrPixelFormat_Bgra8)
                continue;
            PrDrawFrame* frame = nullptr;
            PrStatus rendered = PrStatus_Ok;
            Times t{};
            HarnessCounters rendering{};
            bool ready = !(onDevice && target.texture.id == 0);
            if (ready && run.repeat)
                harnessRepeat([&] { render(config, frame, target, clear, backgroundPixels, subject, &rendered); });
            if (ready) {
                rendering = measure([&] {
                    return render(config, frame, target, clear, backgroundPixels, subject, &rendered);
                }, &t);
            }
            if (!ready || rendered != PrStatus_Ok) {
                std::fprintf(stderr, "draw_bench: %s failed on %s%s\n", name.c_str(), config.name,
                    target.output.suffix);
                prDrawFrameDestroy(frame);
                run.status = 1;
                continue;
            }
            if (run.imageCodec != nullptr)
                writeImage(run.imageCodec, target, onDevice,
                    std::string(run.images) + "/" + name + " - " + config.name + target.output.suffix + ".png");
            // The row reports what the frame of the subject's own play holds, before a scroll measure moves it.
            PrDrawStats stats = frame != nullptr ? prDrawFrameStats(frame) : PrDrawStats{};
            if (run.plans != nullptr && onDevice)
                writePlan(frame, std::string(run.plans) + "/" + name + " - " + config.name + target.output.suffix + ".txt");
            double frameMillis = rendering.millis;
            rendering.gpu = t.gpu;
            HarnessCounts counts{};
            harnessCountsAdd(&counts, "render", rendering);
            if (onDevice) {
                // The steady measures draw with the pipelines that the generic program stands in for while they
                // compile, as a frame after them does.
                double settling = nowMillis();
                while (prDrawFrameStats(frame).compilingPipelines != 0 && nowMillis() - settling < kSettleMillis)
                    render(config, frame, target, clear, backgroundPixels, subject, &rendered);
                Times drawn{};
                HarnessCounters drawCost = measure([&] {
                    return drawPasses(config, frame, target, clear, backgroundPixels, subject, &rendered);
                }, &drawn);
                drawCost.gpu = drawn.gpu;
                harnessCountsAdd(&counts, "draw", drawCost);
                Times steady{};
                HarnessCounters steadyCost = measure([&] {
                    return steadyFrames(config, frame, target, clear, backgroundPixels, subject, &rendered);
                }, &steady);
                steadyCost = harnessEach(steadyCost, kSteadyFrames);
                steadyCost.gpu = steady.gpu;
                harnessCountsAdd(&counts, "frames", steadyCost);
                stats = prDrawFrameStats(frame);
                if (subject.scroll()) {
                    Times scrolled{};
                    HarnessCounters scrollCost = measure([&] {
                        return steadyFrames(config, frame, target, clear, backgroundPixels, subject, &rendered, true);
                    }, &scrolled);
                    scrollCost = harnessEach(scrollCost, kSteadyFrames);
                    scrollCost.gpu = scrolled.gpu;
                    harnessCountsAdd(&counts, "scroll", scrollCost);
                    subject.record();
                }
            }
            prDrawFrameDestroy(frame);
            // Recording belongs to the subject, whichever renderer renders it, so it goes on the first row.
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
            const PrDrawPlanCounts& planned = stats.plan;
            harnessAppendFormat(&row, "{\"name\": \"%s / %s%s\", \"bytes\": %llu%s, %s, \"passes\": %u, \"plan passes\": %u, "
                "\"splits\": %u, \"surfaces\": %u, \"surface pixels\": %llu, \"draws\": %u, \"pipelines\": %u, "
                "\"plan draws\": %u, \"primitives\": %u, \"fragments taken\": %u, \"fragments planned\": %u, "
                "\"culled\": %u, \"occluded\": %u, \"atlas\": %u, \"upload\": %llu",
                name.c_str(), config.name, target.output.suffix, static_cast<unsigned long long>(subject.bytes()), recording,
                timing, stats.devicePasses, planned.passes, planned.splits, planned.surfaces,
                static_cast<unsigned long long>(planned.surfacePixels), stats.deviceDraws, stats.devicePipelines,
                planned.draws, stats.primitives, stats.fragmentsTaken, stats.fragmentsPlanned, planned.culled,
                planned.occluded, stats.atlasRasterized, static_cast<unsigned long long>(stats.uploadBytes));
            // The surfaces that each cause made and their pixels.
            for (uint32_t c = 0; c < PrDrawSurfaceCause_Count; ++c) {
                PrStringView cause = prDrawSurfaceCauseName(PrDrawSurfaceCause(c));
                const PrDrawSurfaceStats& surfaces = planned.surfaceCauses[c];
                harnessAppendFormat(&row, ", \"%.*s surfaces\": %u, \"%.*s surface pixels\": %llu",
                    int(cause.size), cause.data, surfaces.count, int(cause.size), cause.data,
                    static_cast<unsigned long long>(surfaces.pixels));
            }
            // The surfaces that the frame keeps: those that the plan read and those that it drew, and their texels.
            harnessAppendFormat(&row, ", \"kept surfaces\": %u, \"kept surfaces drawn\": %u, \"kept texels\": %llu",
                planned.keptSurfaces, planned.keptSurfacesDrawn, static_cast<unsigned long long>(stats.keptTexels));
            // The bytes of the surface textures that the executor keeps for its frames.
            harnessAppendFormat(&row, ", \"surface bytes\": %llu", static_cast<unsigned long long>(stats.surfaceBytes));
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
            if (!createdPipelines.empty()) {
                prTextBufferAppend(&row, ", \"created\": [");
                for (size_t i = 0; i < createdPipelines.size(); ++i)
                    harnessAppendFormat(&row, "%s%s", i != 0 ? ", " : "", createdPipelines[i].c_str());
                prTextBufferAppend(&row, "]");
                createdPipelines.clear();
            }
            prTextBufferAppend(&row, "}");
            harnessWriteLine(prTextBufferView(&row));
            prTextBufferReset(&row);
            std::fflush(stdout);
        }
    }
    // The subject's rows are written, so the caches may evict its images.
    trimConfigs();
}

// Returns the name of a row: the collection's, the item's number from one, and the item's.
std::string rowName(const char* collection, uint32_t index, const char* item) {
    return fileNameOf(collection) + " " + (index < 9 ? "0" : "") + std::to_string(index + 1) + " " + fileNameOf(item);
}

} // namespace

int main(int argc, char** argv) {
    prCrashHandler();
    setDrawingFiles(systemFiles(), programResources());
    std::vector<const char*> collectionNames;
    std::vector<const char*> drawings;
    std::vector<std::string> pages;
    float pixelRatio = 2;
    Run run{};
    PrTextShaperBackend shaper = PrTextShaperBackend_Default;
    PrGpuDeviceOptions deviceOptions = prGpuDeviceOptionsDefault();
    PrTextureCachePack pack = PrTextureCachePack_Auto;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--renderer") == 0 && i + 1 < argc)
            run.configNames.push_back(argv[++i]);
        else if (std::strcmp(argv[i], "--collection") == 0 && i + 1 < argc)
            collectionNames.push_back(argv[++i]);
        else if (std::strcmp(argv[i], "--page") == 0 && i + 1 < argc)
            pages.push_back(argv[++i]);
        else if (std::strcmp(argv[i], "--images") == 0 && i + 1 < argc)
            run.images = argv[++i];
        else if (std::strcmp(argv[i], "--plans") == 0 && i + 1 < argc)
            run.plans = argv[++i];
        else if (std::strcmp(argv[i], "--write") == 0 && i + 1 < argc)
            run.write = argv[++i];
        else if (std::strcmp(argv[i], "--repeat") == 0)
            run.repeat = true;
        else if (std::strcmp(argv[i], "--slots") == 0)
            deviceOptions.slotsOnly = true;
        else if (std::strcmp(argv[i], "--pipelines") == 0)
            deviceOptions.pipelineCreated = pipelineCreated;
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
    run.configs = createConfigs(device, pack);
    if (run.configNames.empty() && !run.configs.empty())
        run.configNames.push_back(run.configs[defaultConfig(run.configs)].name);
    PrCompressCodecSet* compressCodec =
        run.images != nullptr || run.write != nullptr ? prCompressCodecSetCreateDefault() : nullptr;
    run.imageCodec = compressCodec != nullptr ? prImageCodecSetCreateDefault(compressCodec) : nullptr;
    run.writeCompress = compressCodec;
    run.writeImages = run.imageCodec;
    for (const Collection& collection : kCollections) {
        if (!matches(collectionNames, collection.name))
            continue;
        Targets targets(device, uint32_t(kWidth * pixelRatio), uint32_t(kHeight * pixelRatio));
        for (uint32_t d = 0; d < collection.drawings().count(); ++d) {
            const Drawing& drawing = collection.drawings()[d];
            if (!named(drawing.name, d, drawings))
                continue;
            DrawingSubject subject(drawing, shaper, pixelRatio);
            measureSubject(run, rowName(collection.name, d, drawing.name), subject, targets);
        }
    }
    if (!pages.empty() && matches(collectionNames, "Pages")) {
        std::unique_ptr<PrTextShaper, decltype(&prTextShaperDestroy)> pageShaper(prTextShaperCreate(shaper),
            prTextShaperDestroy);
        // The threads that the pages' restyles share with this one, which outlive the host. Renderers draw on this
        // thread alone.
        uint32_t cores = prThreadHardwareCount();
        std::unique_ptr<PrTaskPool, decltype(&prTaskPoolDestroy)> workers(
            cores > 1 ? prTaskPoolCreate(PrTaskPoolBackend_Default, cores - 1) : nullptr, prTaskPoolDestroy);
        page_host::PageHost host(pageShaper.get(), nullptr);
        host.setWorkers(workers.get());
        host.disableScripts();
        host.useVirtualTime();
        Targets targets(device, uint32_t(kPageViewport.x * pixelRatio), uint32_t(kPageViewport.y * pixelRatio));
        for (uint32_t p = 0; p < uint32_t(pages.size()); ++p) {
            std::string stem = std::filesystem::path(pages[p]).stem().string();
            if (!named(stem.c_str(), p, drawings))
                continue;
            PageSubject subject(host, pages[p], pixelRatio);
            measureSubject(run, rowName("Pages", p, stem.c_str()), subject, targets);
        }
    }
    scenes::scenesClose();
    prImageCodecSetDestroy(run.imageCodec);
    prCompressCodecSetDestroy(compressCodec);
    destroyConfigs(run.configs);
    prTextureRelease(gVideoFrame);
    prGpuDeviceDestroy(device);
    releaseDrawings();
    return run.status;
}
